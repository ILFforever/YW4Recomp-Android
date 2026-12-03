/* Android feasibility probe: can an app process reserve the guest address space
 * 0x7000000000 - 0x7800000000 (runtime/include/yw4load.h) the way runtime/src/loader.c does?
 *
 * Built two ways from this one file:
 *   - libyw4probe.so in a NativeActivity APK (the real case: a zygote-forked app process with ART loaded).
 *     Runs once from a constructor (as early as our code can run) and once from ANativeActivity_onCreate.
 *   - a plain executable (-DPROBE_EXE) for `adb shell`, for comparison.
 * Results go to logcat (tag yw4probe) and stdout. */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define LO 0x7000000000ull
#define HI 0x7800000000ull

static char report[32768];
static size_t report_len;

#ifndef PROBE_EXE
static void journal_line(char kind, const char *text);
#endif

void out(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "yw4probe", buf);
#endif
#ifdef PROBE_EXE
    puts(buf);
#endif
    int n = snprintf(report + report_len, sizeof report - report_len, "%s\n", buf);
    if (n > 0 && report_len + (size_t)n < sizeof report) report_len += (size_t)n;
#ifndef PROBE_EXE
    journal_line('L', buf);
#endif
}

/* Reserve [addr, addr+size) exactly, as loader.c does. Returns 1 if it worked (and unmaps it again unless keep). */
static int try_reserve(uint64_t addr, uint64_t size, int keep) {
    void *p = mmap((void *)(uintptr_t)addr, size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return 0;
    if ((uint64_t)(uintptr_t)p != addr) { munmap(p, size); return 0; }  /* old kernel: flag ignored, hint missed */
    if (!keep) munmap(p, size);
    return 1;
}

/* Version 2 (after the first phone run, 2026-12-03): Android's libraries sat in the top ~2.2 GiB of the range.
 * Now also: where they start, the big free gaps, and whether the whole 32 GiB window fits somewhere lower. */
static int verdict_now, verdict_low, verdict_trim;

static void probe(const char *when) {
    out("=== %s ===", when);
    FILE *f = fopen("/proc/self/maps", "r");
    uint64_t top = 0, inside = 0, total = 0, lowest_in = 0, prev_end = 0x10000;
    char line[512], lowest_line[512] = "";
    struct { uint64_t a, b; } gaps[16];
    int ngaps = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            uint64_t a, b;
            if (sscanf(line, "%" SCNx64 "-%" SCNx64, &a, &b) != 2) continue;
            total++;
            if (b > top && b < (1ull << 56)) top = b;
            if (a > prev_end && a - prev_end >= (4ull << 30) && ngaps < 16) gaps[ngaps].a = prev_end, gaps[ngaps++].b = a;
            if (b > prev_end) prev_end = b;
            if (a < HI && b > LO) {
                if (!inside++) {
                    lowest_in = a;
                    line[strcspn(line, "\n")] = 0;
                    snprintf(lowest_line, sizeof lowest_line, "%s", line);
                }
            }
        }
        fclose(f);
    }
    int bits = 0;
    while (bits < 64 && (1ull << bits) < top) bits++;
    out("mappings: %" PRIu64 " total, %" PRIu64 " inside 0x7000000000-0x7800000000", total, inside);
    if (inside) out("lowest one inside: %s", lowest_line);
    out("highest mapping ends at %#" PRIx64 " -> about %d-bit user address space", top, bits);
    out("free gaps of 4 GiB or more:");
    for (int i = 0; i < ngaps; i++)
        out("  %#011" PRIx64 " - %#011" PRIx64 "  (%" PRIu64 " GiB)", gaps[i].a, gaps[i].b, (gaps[i].b - gaps[i].a) >> 30);

    int whole = try_reserve(LO, HI - LO, 0);
    out("reserve whole 32 GiB at 0x7000000000 (today's layout): %s", whole ? "OK" : "FAILED");
    int trim = try_reserve(LO, 0x0600000000ull, 0);
    out("reserve 24 GiB at 0x7000000000 (top trimmed off): %s", trim ? "OK" : "FAILED");
    struct { uint64_t a; int ok; } low[] = {{0x1000000000ull}, {0x2000000000ull}, {0x4000000000ull}};
    int any_low = 0;
    for (unsigned i = 0; i < 3; i++) {
        low[i].ok = try_reserve(low[i].a, HI - LO, 0);
        any_low |= low[i].ok;
        out("reserve whole 32 GiB at %#" PRIx64 " (moved lower): %s", low[i].a, low[i].ok ? "OK" : "FAILED");
    }
    verdict_now = whole, verdict_trim = trim, verdict_low = any_low;
    (void)lowest_in;
    struct { const char *name; uint64_t a, s; } parts[] = {
        {"stacks 0x7000000000", 0x7000000000ull, 0x0040000000ull},
        {"TLR 0x7040000000", 0x7040000000ull, 0x0000100000ull},
        {"host fns 0x7080000000", 0x7080000000ull, 0x0000100000ull},
        {"main image 0x7100000000 (1 GiB)", 0x7100000000ull, 0x0040000000ull},
        {"heap 0x7200000000 (6 GiB)", 0x7200000000ull, 0x0180000000ull},
        {"alias 0x7400000000 (4 GiB)", 0x7400000000ull, 0x0100000000ull},
    };
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++)
        out("  %-34s %s", parts[i].name, try_reserve(parts[i].a, parts[i].s, 0) ? "OK" : "FAILED");

    /* The heap must also be usable: commit and touch 256 MiB of it. */
    if (try_reserve(0x7200000000ull, 0x0180000000ull, 1)) {
        void *h = (void *)(uintptr_t)0x7200000000ull;
        int ok = mprotect(h, 256u << 20, PROT_READ | PROT_WRITE) == 0;
        if (ok) memset(h, 0x5A, 256u << 20);
        out("commit + write 256 MiB of heap: %s", ok ? "OK" : strerror(errno));
        munmap(h, 0x0180000000ull);
    }
}

#ifdef PROBE_EXE
int main(void) {
    probe("plain executable (adb shell)");
    return 0;
}
#else
#include <jni.h>
#include <sys/utsname.h>
void gpu_probe(void);
extern int gpu_missing_must;
extern char gpu_summary[];
void share_probe(void);
extern char share_summary[];
#include <fcntl.h>
#include <unistd.h>

/* Crash journal (v5.1): every report line and every step's begin/end go to files/journal.txt as they happen. A step
 * with a begin but no end on the next start crashed the app: it joins files/skip.txt and is skipped from then on, so
 * one crashing try can't hide the results of the others. */
static char journal_path[512], skip_path[512];
static char skip_names[2048];  /* one name per line */
static char crashed_list[512]; /* skipped this run, for the verdict */

static void journal_line(char kind, const char *text) {
    if (!journal_path[0]) return;
    int fd = open(journal_path, O_WRONLY | O_APPEND | O_CREAT, 0600);
    if (fd < 0) return;
    char line[600];
    int n = snprintf(line, sizeof line, "%c %s\n", kind, text);
    if (n > 0) write(fd, line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
    close(fd);
}

static int read_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    buf[n > 0 ? n : 0] = 0;
    return n > 0;
}

static int in_skip_list(const char *name) {
    size_t l = strlen(name);
    for (const char *p = skip_names; (p = strstr(p, name)); p += l)
        if ((p == skip_names || p[-1] == '\n') && (p[l] == '\n' || p[l] == 0)) return 1;
    return 0;
}

/* Returns 0 (and reports it) if this step crashed the app on an earlier run. */
int step_begin(const char *name) {
    if (in_skip_list(name)) {
        out("  [%s] SKIPPED: it crashed the app on an earlier run", name);
        size_t l = strlen(crashed_list);
        snprintf(crashed_list + l, sizeof crashed_list - l, "%s%s", l ? ", " : "", name);
        return 0;
    }
    journal_line('B', name);
    return 1;
}

void step_end(const char *name) { journal_line('E', name); }

/* Called by Main.java before run(): where the journal lives; finds last run's crashed step. */
JNIEXPORT jstring JNICALL Java_dev_yw4recomp_probe_Main_setDir(JNIEnv *env, jclass cls, jstring jdir, jboolean forget) {
    (void)cls;
    const char *dir = (*env)->GetStringUTFChars(env, jdir, NULL);
    snprintf(journal_path, sizeof journal_path, "%s/journal.txt", dir);
    snprintf(skip_path, sizeof skip_path, "%s/skip.txt", dir);
    (*env)->ReleaseStringUTFChars(env, jdir, dir);
    if (forget) unlink(skip_path);

    static char old[65536];
    char crashed[128] = "", last_lines[2048] = "";
    if (read_file(journal_path, old, sizeof old)) {
        char pending[128] = "";
        for (char *line = strtok(old, "\n"); line; line = strtok(NULL, "\n")) {
            if (line[0] == 'B' && line[1] == ' ') {  /* a step starts: only its own lines are kept */
                snprintf(pending, sizeof pending, "%s", line + 2);
                last_lines[0] = 0;
            } else if (line[0] == 'E' && line[1] == ' ' && !strcmp(pending, line + 2)) {
                pending[0] = 0;
            } else if (line[0] == 'L' && pending[0]) {  /* the crashed step's own lines, last ones kept */
                size_t l = strlen(last_lines);
                if (l > sizeof last_lines - 200) {  /* full: drop whole lines from the front */
                    char *cut = strchr(last_lines + 600, '\n');
                    if (cut) memmove(last_lines, cut + 1, strlen(cut + 1) + 1);
                    else last_lines[0] = 0;
                }
                snprintf(last_lines + strlen(last_lines), sizeof last_lines - strlen(last_lines), "    | %s\n", line + 2);
            }
        }
        if (pending[0]) {
            snprintf(crashed, sizeof crashed, "%s", pending);
            int fd = open(skip_path, O_WRONLY | O_APPEND | O_CREAT, 0600);
            if (fd >= 0) {
                write(fd, pending, strlen(pending));
                write(fd, "\n", 1);
                close(fd);
            }
        }
    }
    read_file(skip_path, skip_names, sizeof skip_names);
    unlink(journal_path);
    char msg[2400];
    if (crashed[0]) snprintf(msg, sizeof msg, "Last run crashed in step: %s\n%s", crashed, last_lines);
    else msg[0] = 0;
    if (crashed[0]) journal_line('L', msg);
    return (*env)->NewStringUTF(env, msg);
}

__attribute__((constructor)) static void early(void) { probe("app process: library load (earliest)"); }

/* Called by Main.java: runs the probe again with the app fully up and returns everything as text. */
JNIEXPORT jstring JNICALL Java_dev_yw4recomp_probe_Main_run(JNIEnv *env, jclass cls) {
    (void)cls;
    struct utsname u;
    if (uname(&u) == 0) out("kernel %s, machine %s", u.release, u.machine);
    if (step_begin("memory layout")) probe("app process: screen open"), step_end("memory layout");
    if (step_begin("GPU features")) gpu_probe(), step_end("GPU features");
    share_probe();
    out("PROBE DONE (v5.1)");
    out("VERDICT memory: today's layout %s | 24 GiB trimmed %s | moved lower %s", verdict_now ? "FITS" : "CLASHES",
        verdict_trim ? "FITS" : "CLASHES", verdict_low ? "FITS" : "CLASHES");
    if (gpu_missing_must) out("VERDICT GPU: missing %s", gpu_summary);
    else out("VERDICT GPU: has everything the runtime needs today");
    out("VERDICT GPU memory at the game address: %s", share_summary);
    if (crashed_list[0]) out("VERDICT crashed the app (skipped this run): %s", crashed_list);
    return (*env)->NewStringUTF(env, report);
}
#endif
