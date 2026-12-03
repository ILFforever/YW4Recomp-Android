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
__attribute__((constructor)) static void early(void) { probe("app process: library load (earliest)"); }

/* Called by Main.java: runs the probe again with the app fully up and returns everything as text. */
JNIEXPORT jstring JNICALL Java_dev_yw4recomp_probe_Main_run(JNIEnv *env, jclass cls) {
    (void)cls;
    struct utsname u;
    if (uname(&u) == 0) out("kernel %s, machine %s", u.release, u.machine);
    probe("app process: screen open");
    gpu_probe();
    share_probe();
    out("PROBE DONE (v5)");
    out("VERDICT memory: today's layout %s | 24 GiB trimmed %s | moved lower %s", verdict_now ? "FITS" : "CLASHES",
        verdict_trim ? "FITS" : "CLASHES", verdict_low ? "FITS" : "CLASHES");
    if (gpu_missing_must) out("VERDICT GPU: missing %s", gpu_summary);
    else out("VERDICT GPU: has everything the runtime needs today");
    out("VERDICT GPU memory at the game address: %s", share_summary);
    return (*env)->NewStringUTF(env, report);
}
#endif
