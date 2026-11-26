#include "boot_diagnostic.h"
#include "runtime.h"
#include "startup_phase.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX_EVENTS 300
#define MAX_SNAPSHOTS 6
#define STALL_MS 5000
#define MAX_WAIT_REPORTS 2
#define MIN_REPORTED_WAIT_US 1000000u

static pthread_once_t once = PTHREAD_ONCE_INIT;
static int enabled;
static uint64_t started_ms;
static uint64_t counters[ALN_DIAG_COUNTERS];
static unsigned events;

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void read_setting(void) {
    const char *value = getenv("ALN_BOOT_DIAGNOSTIC");
    enabled = !value || atoi(value) > 0;
    started_ms = now_ms();
}

int aln_boot_diag_enabled(void) {
    pthread_once(&once, read_setting);
    return enabled;
}

void aln_boot_diag_count(int counter) {
    if (counter >= 0 && counter < ALN_DIAG_COUNTERS && aln_boot_diag_enabled())
        __atomic_add_fetch(&counters[counter], 1, __ATOMIC_RELAXED);
}

static double elapsed_s(void) { return (double)(now_ms() - started_ms) / 1000.0; }

void aln_boot_diag_event(const char *format, ...) {
    if (!aln_boot_diag_enabled()) return;
    const unsigned n = __atomic_add_fetch(&events, 1, __ATOMIC_RELAXED);
    if (n > MAX_EVENTS) return;
    char text[256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    aln_checkpoint_note(text);
    printf("BootDiag: +%.3f s [thread %lu] %s%s\n", elapsed_s(), aln_thread_id(), text,
           n == MAX_EVENTS ? " (event limit reached)" : "");
}

static uint64_t counter(int which) { return __atomic_load_n(&counters[which], __ATOMIC_RELAXED); }

static void (*gpu_probe)(AlnDiagGpu *out);
void aln_boot_diag_set_gpu_probe(void (*probe)(AlnDiagGpu *out)) { __atomic_store_n(&gpu_probe, probe, __ATOMIC_RELEASE); }
static int sample_gpu(AlnDiagGpu *out) {
    void (*probe)(AlnDiagGpu *) = __atomic_load_n(&gpu_probe, __ATOMIC_ACQUIRE);
    if (!probe) return 0;
    probe(out);
    return 1;
}

static int (*videoout_probe)(int64_t queue, char *line, size_t size);
void aln_boot_diag_set_videoout_probe(int (*probe)(int64_t queue, char *line, size_t size)) {
    __atomic_store_n(&videoout_probe, probe, __ATOMIC_RELEASE);
}

static pthread_mutex_t report_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned wait_reports;

static struct {
    uint64_t flips, progress_ms;
    unsigned taken;
    int armed, have_gpu;
    AlnDiagGpu gpu;
} watch;

static void gpu_progress(uint64_t stalled_ms) {
    AlnDiagGpu now;
    if (!watch.have_gpu || !sample_gpu(&now)) {
        puts("BootDiag: GPU progress not available");
        return;
    }
    char thread[64], pipeline[64];
    if (now.gpu_idle_ms >= 0) snprintf(thread, sizeof(thread), "idle for %lld ms", (long long)now.gpu_idle_ms);
    else snprintf(thread, sizeof(thread), "busy");
    if (now.pipeline_build_ms >= 0)
        snprintf(pipeline, sizeof(pipeline), "a pipeline build running for %lld ms", (long long)now.pipeline_build_ms);
    else snprintf(pipeline, sizeof(pipeline), "no pipeline build running");
    printf("BootDiag: in the last %llu ms: %llu flip requests, %llu draws, %llu pipelines built, GPU tick waits %llu ms; "
           "GPU command thread %s; %s\n",
           (unsigned long long)stalled_ms, (unsigned long long)(now.flip_requests - watch.gpu.flip_requests),
           (unsigned long long)(now.draws - watch.gpu.draws),
           (unsigned long long)(now.pipelines_built - watch.gpu.pipelines_built),
           (unsigned long long)(now.tick_wait_ms - watch.gpu.tick_wait_ms), thread, pipeline);
}

static void snapshot(unsigned number, uint64_t stalled_ms) {
    const uint64_t closes_begun = counter(ALN_DIAG_AVPLAYER_CLOSE_BEGIN), closes_done = counter(ALN_DIAG_AVPLAYER_CLOSE_END);
    printf("BootDiag: snapshot %u at +%.3f s: no guest flip for %llu ms (flips=%llu, presents=%llu), phase '%s'\n", number,
           elapsed_s(), (unsigned long long)stalled_ms, (unsigned long long)counter(ALN_DIAG_FLIP),
           (unsigned long long)counter(ALN_DIAG_PRESENT), aln_startup_phase_current());
    printf("BootDiag: AvPlayer %llu open, %llu closing\n",
           (unsigned long long)(counter(ALN_DIAG_AVPLAYER_OPEN) - closes_done),
           (unsigned long long)(closes_begun - closes_done));
    gpu_progress(stalled_ms);
    runtime_thread_diag_dump();
    runtime_sema_diag_dump();
    runtime_savedata_report();
    runtime_file_report();
    printf("BootDiag: end of snapshot %u\n", number);
}

static void watch_from(uint64_t now) {
    watch.flips = counter(ALN_DIAG_FLIP);
    watch.progress_ms = now;
    watch.armed = 1;
    watch.have_gpu = sample_gpu(&watch.gpu);
}

void aln_boot_diag_watch_reset(uint64_t now) {
    watch_from(now);
    watch.taken = 0;
}

int aln_boot_diag_poll(uint64_t now) {
    pthread_mutex_lock(&report_lock);
    const uint64_t flips = counter(ALN_DIAG_FLIP);
    if (flips != watch.flips) {
        if (!watch.armed)
            printf("BootDiag: guest flips resumed %llu ms after the last one (snapshot %u; checked once a second)\n",
                   (unsigned long long)(now - watch.progress_ms), watch.taken);
        watch_from(now);
    } else if (watch.armed && now - watch.progress_ms >= STALL_MS && watch.taken < MAX_SNAPSHOTS) {
        watch.armed = 0;
        snapshot(++watch.taken, now - watch.progress_ms);
    }
    const int more = watch.taken < MAX_SNAPSHOTS || !watch.armed;
    pthread_mutex_unlock(&report_lock);
    return more;
}

uint64_t aln_boot_diag_flips(void) { return counter(ALN_DIAG_FLIP); }

void aln_boot_diag_wait_timeout(uint64_t now, int64_t queue, uint32_t timeout_us, uint64_t flips_before) {
    if (!aln_boot_diag_enabled() || timeout_us < MIN_REPORTED_WAIT_US || flips_before == 0 ||
        counter(ALN_DIAG_FLIP) != flips_before)
        return;
    char video[768] = "";
    int (*probe)(int64_t, char *, size_t) = __atomic_load_n(&videoout_probe, __ATOMIC_ACQUIRE);
    if (probe && !probe(queue, video, sizeof(video))) return;
    pthread_mutex_lock(&report_lock);
    if (wait_reports < MAX_WAIT_REPORTS) {
        ++wait_reports;
        printf("FlipStall: report %u of %d at +%.3f s: the game's wait on flip event queue 0x%llx timed out after %u ms "
               "with no guest flip during it (flips=%llu, presents=%llu), phase '%s'\n",
               wait_reports, MAX_WAIT_REPORTS, elapsed_s(), (unsigned long long)queue, timeout_us / 1000,
               (unsigned long long)flips_before, (unsigned long long)counter(ALN_DIAG_PRESENT),
               aln_startup_phase_current());
        printf("FlipStall: %s\n", video[0] ? video : "VideoOut state not available");
        gpu_progress(now - watch.progress_ms);
        runtime_thread_diag_dump();
        printf("FlipStall: end of report %u\n", wait_reports);
        fflush(stdout);
    }
    pthread_mutex_unlock(&report_lock);
}

static void report_equeue_timeout(int64_t queue, uint32_t timeout_us, uint64_t flips_before) {
    aln_boot_diag_wait_timeout(now_ms(), queue, timeout_us, flips_before);
}

static void *watchdog(void *unused) {
    (void)unused;
    do {
        const struct timespec second = {1, 0};
        nanosleep(&second, NULL);
    } while (aln_boot_diag_poll(now_ms()));
    return NULL;
}

void aln_boot_diag_start(void) {
    if (!aln_boot_diag_enabled()) return;
    runtime_thread_track_waits(1);
    runtime_thread_set_equeue_timeout_hook(aln_boot_diag_flips, report_equeue_timeout);
    aln_boot_diag_watch_reset(now_ms());
    pthread_t thread;
    if (pthread_create(&thread, NULL, watchdog, NULL)) {
        puts("BootDiag: watchdog thread not started");
        return;
    }
    pthread_detach(thread);
    printf("BootDiag: enabled; a snapshot follows %d s without a guest flip (at most %d)\n", STALL_MS / 1000, MAX_SNAPSHOTS);
}
