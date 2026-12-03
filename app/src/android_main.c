/* The Android entry point (YW4Recomp-Android).
 *
 * SDL's Java side (SDLActivity) loads libSDL3.so and libmain.so, then calls SDL_main here on its own thread. We set up
 * what the PC gets from its launcher and command line, then run the runtime's own main(), compiled as yw4_main
 * (build.sh: -Dmain=yw4_main for main.c only, so the runtime itself is unchanged).
 *
 * Folders, all inside the app's own folder on shared storage (Android/data/<package>/files: no storage permission
 * needed, reachable over USB file transfer):
 *   <files>/exefs, <files>/romfs   the player's own dump (ExeFS: main + sdk, RomFS: the game data)
 *   <files>/save                   save data (created if missing)
 *   <files>/work/...               the runtime's home (YW4_HOME): shaders, logs, pipeline cache
 *
 * stderr and stdout go to logcat (tag "yw4") as well: the runtime's log (log.c) copies stderr into its file and on to
 * whatever fd 2 was before it started, which is our pipe. */
#include <android/log.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL3/SDL.h>

int yw4_main(int argc, char **argv);

static int log_fd[2];

static void *log_thread(void *arg) {
    (void)arg;
    char buf[2048];
    size_t have = 0;
    for (;;) {
        ssize_t n = read(log_fd[0], buf + have, sizeof buf - 1 - have);
        if (n <= 0) break;
        have += (size_t)n;
        buf[have] = 0;
        char *start = buf, *nl;
        while ((nl = strchr(start, '\n'))) {
            *nl = 0;
            __android_log_write(ANDROID_LOG_INFO, "yw4", start);
            start = nl + 1;
        }
        have = strlen(start);
        memmove(buf, start, have + 1);
        if (have == sizeof buf - 1) {  /* a line longer than the buffer: send it in parts */
            __android_log_write(ANDROID_LOG_INFO, "yw4", buf);
            have = 0;
        }
    }
    return NULL;
}

static void log_to_logcat(void) {
    if (pipe(log_fd) != 0) return;
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    dup2(log_fd[1], 1);
    dup2(log_fd[1], 2);
    pthread_t t;
    pthread_create(&t, NULL, log_thread, NULL);
    pthread_detach(t);
}

/* Phone CPUs mix fast and slow cores (Snapdragon 8 Gen 2: three A510 at capacity 280, four at 855, one X3 at 1024).
 * The game's busy threads (the guest's main thread, the GPU worker) placed on a slow core take three times as long.
 * Keep this thread, and every thread made from it afterwards (they inherit it: the runtime and the game's threads),
 * off the cores with less than half the fastest one's capacity. YW4_ALL_CORES=1: no change. */
static void avoid_slow_cores(void) {
    if (getenv("YW4_ALL_CORES") && atoi(getenv("YW4_ALL_CORES")) > 0) return;
    long cap[64];
    int n = 0;
    long best = 0;
    for (; n < 64; n++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", n);
        FILE *f = fopen(path, "r");
        if (!f) {  /* no capacity file: the highest speed instead */
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", n);
            f = fopen(path, "r");
        }
        if (!f) break;
        if (fscanf(f, "%ld", &cap[n]) != 1) cap[n] = 0;
        fclose(f);
        if (cap[n] > best) best = cap[n];
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    int kept = 0;
    char list[256] = "";
    for (int i = 0; i < n; i++)
        if (cap[i] * 2 >= best) {
            CPU_SET(i, &set);
            kept++;
            snprintf(list + strlen(list), sizeof list - strlen(list), "%s%d", strlen(list) ? "," : "", i);
        }
    if (!kept || kept == n) {
        fprintf(stderr, "yw4-android: cores: %d, all alike: no change\n", n);
        return;
    }
    if (sched_setaffinity(0, sizeof set, &set) == 0)
        fprintf(stderr, "yw4-android: cores: the game runs on %s (%d of %d: the slow ones left out)\n", list, kept, n);
    else
        fprintf(stderr, "yw4-android: cores: sched_setaffinity failed: %s\n", strerror(errno));
}

static int is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void make_dir(const char *p) {
    if (mkdir(p, 0770) != 0 && errno != EEXIST) fprintf(stderr, "yw4-android: cannot create %s: %s\n", p, strerror(errno));
}

__attribute__((visibility("default"))) int SDL_main(int argc, char **argv) {
    (void)argc, (void)argv;
    log_to_logcat();
    /* landscape only, either way up. The manifest asks for it, but SDL sets the orientation again from the window
     * (any, for a resizable one) unless told */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    const char *files = SDL_GetAndroidExternalStoragePath();
    if (!files) {
        fprintf(stderr, "yw4-android: no external storage path: %s\n", SDL_GetError());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "YW4 Recomp", "The app's storage folder isn't available.", NULL);
        return 1;
    }
    static char exefs[1024], romfs[1024], save[1024], work[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", files);
    snprintf(romfs, sizeof romfs, "%s/romfs", files);
    snprintf(save, sizeof save, "%s/save", files);
    snprintf(work, sizeof work, "%s/work", files);
    make_dir(files);
    make_dir(save);
    make_dir(work);
    fprintf(stderr, "yw4-android: files folder %s\n", files);
    if (!is_dir(exefs) || !is_dir(romfs)) {
        char msg[1600];
        snprintf(msg, sizeof msg,
                 "The game files aren't there yet.\n\nCopy your own dump into the app's folder:\n%s\n\n"
                 "  exefs/  (main, sdk)\n  romfs/  (the game data)\n\nThen start the app again.", files);
        fprintf(stderr, "yw4-android: missing %s or %s\n", exefs, romfs);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "YW4 Recomp", msg, NULL);
        return 1;
    }
    setenv("YW4_HOME", files, 1); /* the runtime chdirs here: work/... paths resolve inside it */
    /* <files>/env.txt: KEY=VALUE lines set as environment variables before the runtime starts (the PC's
     * environment switches, docs/debugging.md), for testing without a rebuild. # starts a comment. */
    {
        char envp[1100], line[600];
        snprintf(envp, sizeof envp, "%s/env.txt", files);
        FILE *f = fopen(envp, "r");
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (line[0] == '#' || !eq) continue;
            *eq = 0;
            setenv(line, eq + 1, 1);
            fprintf(stderr, "yw4-android: env.txt: %s=%s\n", line, eq + 1);
        }
        if (f) fclose(f);
    }
    static char *args[5];
    args[0] = "yw4", args[1] = exefs, args[2] = romfs, args[3] = save, args[4] = NULL;
    /* First start (no settings.ini yet): the game's shadow pass and mask. Ours makes the Adreno 740 driver reset the
     * GPU on every frame in outdoor scenes (one frame per ~10 s, the whole phone stalls; 2026-12-03, for upstream to
     * fix). Set as environment only now, so the first settings save keeps them and the settings menu decides after. */
    {
        char ini[1100];
        snprintf(ini, sizeof ini, "%s/settings.ini", files);
        if (access(ini, F_OK) != 0) {
            setenv("YW4_SHADOWS", "game", 0);
            setenv("YW4_SHADOW_MASK", "game", 0);
            fprintf(stderr, "yw4-android: first start: the game's shadow pass and mask (ours hangs Adreno GPUs)\n");
        }
    }
    avoid_slow_cores();  /* last, so the threads the runtime makes from here inherit it */
    int rc = yw4_main(4, args);
    fprintf(stderr, "yw4-android: the runtime returned %d\n", rc);
    return rc;
}
