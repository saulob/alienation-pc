/* ALN-VECBNJ: the stall watchdog (boot_diagnostic.c) over the real save data layer, on one controlled clock. A stall
 * inside a slow save commit and a GPU-side stall during combat produce snapshots that tell them apart; the watchdog
 * reports when flips resume, never takes the save lock and stays bounded. No real sleeps, no window, no GPU. */
#include "boot_diagnostic.h"
#include "runtime.h"
#include "test_root_guard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0777)
#endif

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

/* The game's main thread, as runtime_thread.c records and lists it. */
static const char *main_wait;
void runtime_thread_note_wait(const char *point, uintptr_t object) { (void)object; main_wait = point; }
void runtime_thread_track_waits(int enabled) { (void)enabled; }
static uint64_t (*hook_begin)(void);
void runtime_thread_set_equeue_timeout_hook(uint64_t (*begin)(void), void (*timed_out)(int64_t, uint32_t, uint64_t)) {
    (void)timed_out;
    hook_begin = begin;
}
void runtime_thread_diag_dump(void) {
    if (main_wait) printf("BootDiag:   'main' (host) in %s (0x0) for 0 ms\n", main_wait);
    else printf("BootDiag:   'main' (host) running or in an untracked call\n");
}
void runtime_sema_diag_dump(void) {}
static int32_t error_slot;
int32_t *runtime_errno(void) { return &error_slot; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct { int32_t user; int32_t pad; const void *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef int32_t (ABI *InitFn)(const void *);
typedef int32_t (ABI *MountFn)(const Mount1 *, MountResult *);
typedef int32_t (ABI *UmountFn)(const MountPoint *);
static MountFn save_mount;
static UmountFn save_umount;

static char root[512], user_dir[600], log_path[700];
static uint64_t now = 1000000;
static uint64_t test_clock(void) { return now; }

static AlnDiagGpu gpu;
static void gpu_probe(AlnDiagGpu *out) { *out = gpu; }

static int saved_stdout = -1;
static void capture_begin(void) {
    fflush(stdout);
    saved_stdout = dup(fileno(stdout));
    if (!freopen(log_path, "w", stdout)) printf("FAIL: cannot capture stdout\n");
}
static void capture_end(char *out, size_t size) {
    fflush(stdout);
    dup2(saved_stdout, fileno(stdout));
    close(saved_stdout);
    out[0] = 0;
    FILE *f = fopen(log_path, "rb");
    if (!f) return;
    size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    size_t kept = 0;
    for (size_t i = 0; i < n; ++i)
        if (out[i] != '\r') out[kept++] = out[i];
    out[kept] = 0;
}
static int count(const char *text, const char *needle) {
    int found = 0;
    for (const char *at = text; (at = strstr(at, needle)); at += strlen(needle)) ++found;
    return found;
}
static int lines(const char *text) { return count(text, "\n"); }

/* One second of the game: a flip, the GPU work behind it, then the watchdog's once-a-second check. */
static void play_second(void) {
    aln_boot_diag_count(ALN_DIAG_FLIP);
    aln_boot_diag_count(ALN_DIAG_PRESENT);
    gpu.flip_requests += 60;
    gpu.draws += 3000;
    now += 1000;
    aln_boot_diag_poll(now);
}

static void test_steady_hour_is_silent(void) {
    char log[256];
    aln_boot_diag_watch_reset(now);
    capture_begin();
    for (int i = 0; i < 3600; ++i) play_second();
    capture_end(log, sizeof(log));
    CHECK(log[0] == 0);
}

static void test_without_gpu_probe(void) {
    char log[4096];
    aln_boot_diag_watch_reset(now);
    capture_begin();
    for (int i = 0; i < 5; ++i) { now += 1000; aln_boot_diag_poll(now); }
    capture_end(log, sizeof(log));
    CHECK(count(log, "BootDiag: snapshot 1 at +") == 1 && strstr(log, "no guest flip for 5000 ms") != NULL);
    CHECK(strstr(log, "BootDiag: GPU progress not available\n") != NULL);
    play_second();
}

/* The game's main thread blocks in sceSaveDataUmount: the commit's fsync takes 6 s while the GPU waits for work. */
static int sync_seconds;
static void stalled_sync(const char *phase) {
    if (strcmp(phase, "file sync")) return;
    for (int i = 1; i <= sync_seconds; ++i) {
        now += 1000;
        gpu.gpu_idle_ms = i * 1000;
        aln_boot_diag_poll(now);
    }
}
static void test_stall_inside_save_commit(void) {
    char log[8192];
    MountResult r;
    DirName dir; memset(&dir, 0, sizeof(dir)); snprintf(dir.data, sizeof(dir.data), "EXPLOSION");
    Mount1 m; memset(&m, 0, sizeof(m));
    m.user = 1; m.dir = &dir; m.blocks = 1024; m.mode = 2 | 4;
    aln_boot_diag_set_gpu_probe(gpu_probe);
    aln_boot_diag_watch_reset(now);
    for (int i = 0; i < 3; ++i) play_second();
    sync_seconds = 6;
    runtime_savedata_set_test_hooks(test_clock, stalled_sync);
    CHECK(save_mount(&m, &r) == 0);
    char guest[64];
    snprintf(guest, sizeof(guest), "%s/savedata.dat", r.point.data);
    const int64_t fd = runtime_file_open(guest, 1 | 0x200 | 0x400, 0644);
    CHECK(fd >= 0 && runtime_file_write((int)fd, "checkpoint", 10) == 10);
    runtime_file_close((int)fd);
    gpu.gpu_idle_ms = 0;
    capture_begin();
    const int32_t unmounted = save_umount(&r.point);
    gpu.gpu_idle_ms = -1;
    play_second();
    capture_end(log, sizeof(log));
    runtime_savedata_set_test_hooks(NULL, NULL);
    CHECK(unmounted == 0);
    CHECK(count(log, "BootDiag: snapshot ") == 1 && strstr(log, "BootDiag: snapshot 1 at +") != NULL);
    CHECK(strstr(log, "no guest flip for 5000 ms (flips=") != NULL);
    CHECK(strstr(log, "BootDiag: in the last 5000 ms: 0 flip requests, 0 draws, 0 pipelines built, GPU tick waits 0 ms; "
                      "GPU command thread idle for 5000 ms; no pipeline build running\n") != NULL);
    CHECK(strstr(log, "BootDiag:   'main' (host) in save data unmount (0x0)") != NULL);
    CHECK(strstr(log, ": unmount, file sync for 5000 ms (operation 5000 ms)") != NULL);
    CHECK(strstr(log, "Save: 'EXPLOSION' written (save data operation ") != NULL && strstr(log, "slowest file sync 6000 ms") != NULL);
    CHECK(strstr(log, "BootDiag: guest flips resumed 7000 ms after the last one (snapshot 1; checked once a second)\n") != NULL);
    const char *begin = strstr(log, "BootDiag: snapshot 1"), *end = strstr(log, "BootDiag: end of snapshot 1\n");
    if (begin && end) {
        char snapshot[4096];
        snprintf(snapshot, sizeof(snapshot), "%.*s", (int)(end - begin), begin);
        CHECK(lines(snapshot) == 6);
    } else {
        CHECK(begin && end);
    }
    CHECK(main_wait == NULL);
}

/* Combat: the game keeps asking for flips and the GPU command thread is busy building pipelines for an explosion; no
 * save is running. The snapshot points at the GPU side, not at the save or the game thread. */
static void test_stall_on_gpu_during_explosion(void) {
    char log[8192];
    aln_boot_diag_watch_reset(now);
    play_second();
    capture_begin();
    for (int i = 1; i <= 5; ++i) {
        now += 1000;
        gpu.flip_requests += i == 1 ? 3 : 0;
        gpu.draws += i == 1 ? 900 : 0;
        gpu.pipelines_built += i <= 2 ? 1 : 0;
        gpu.tick_wait_ms += 940;
        gpu.pipeline_build_ms = i * 1000 - 200;
        aln_boot_diag_poll(now);
    }
    gpu.pipeline_build_ms = -1;
    play_second();
    capture_end(log, sizeof(log));
    CHECK(strstr(log, "BootDiag: in the last 5000 ms: 3 flip requests, 900 draws, 2 pipelines built, GPU tick waits 4700 "
                      "ms; GPU command thread busy; a pipeline build running for 4800 ms\n") != NULL);
    CHECK(strstr(log, "BootDiag:   'main' (host) running or in an untracked call\n") != NULL);
    CHECK(strstr(log, "; no save data operation in progress; last save ") != NULL);
    CHECK(strstr(log, "BootDiag: guest flips resumed 6000 ms after the last one (snapshot 1; checked once a second)\n") != NULL);
}

/* Six snapshots at most, each resume reported once; then the watchdog stops and a seventh stall prints nothing. */
static void test_snapshots_bounded(void) {
    char log[32768];
    aln_boot_diag_watch_reset(now);
    capture_begin();
    int running = 1;
    for (int stall = 0; stall < 6; ++stall) {
        play_second();
        for (int i = 0; i < 8; ++i) { now += 1000; running = aln_boot_diag_poll(now); }
        CHECK(running);
    }
    aln_boot_diag_count(ALN_DIAG_FLIP);
    now += 1000;
    running = aln_boot_diag_poll(now);
    for (int i = 0; i < 8; ++i) { now += 1000; aln_boot_diag_poll(now); }
    capture_end(log, sizeof(log));
    CHECK(!running);
    CHECK(count(log, "BootDiag: snapshot ") == 6 && strstr(log, "BootDiag: snapshot 6 at +") != NULL);
    CHECK(strstr(log, "BootDiag: snapshot 7") == NULL);
    CHECK(count(log, "BootDiag: guest flips resumed ") == 6);
    CHECK(lines(log) <= 6 * 8);
}

/* ALN-8EWF87: the report's game waits 2.4 s on its flip event queue (sceKernelWaitEqueue, Display_Control_Orbis.cpp:568)
 * and asserts when it times out, 2.6 s before the 5 s watchdog would look. The timeout itself reports at once, from the
 * waiting thread, with the VideoOut and presenter state; only for the flip queue, only after a wait without any flip. */
#define FLIP_QUEUE 0x40001
static int probe_calls;
static int videoout_probe(int64_t queue, char *line, size_t size) {
    ++probe_calls;
    snprintf(line, size, "VideoOut flips 308, pending 1 (EOP 1), requests queued 0, last request 2412 ms ago");
    return queue == FLIP_QUEUE;
}
static void game_flip_wait(uint32_t timeout_us, int flip_during_wait) {
    const uint64_t token = hook_begin();
    main_wait = "event queue wait";
    now += timeout_us / 1000;
    if (flip_during_wait) aln_boot_diag_count(ALN_DIAG_FLIP);
    main_wait = NULL;
    aln_boot_diag_wait_timeout(now, FLIP_QUEUE, timeout_us, token);
}
static void test_flip_wait_timeout_reports_at_once(void) {
    char log[16384];
    CHECK(aln_boot_diag_flips() > 0);
    aln_boot_diag_set_videoout_probe(videoout_probe);
    aln_boot_diag_watch_reset(now);
    play_second();

    capture_begin();
    game_flip_wait(16000, 0);          /* a short wait is the game's normal pacing */
    game_flip_wait(2400000, 1);        /* a flip arrived during the wait: no stall */
    aln_boot_diag_wait_timeout(now, 0x40002, 2400000, aln_boot_diag_flips()); /* not the flip queue */
    aln_boot_diag_wait_timeout(now, FLIP_QUEUE, 2400000, 0); /* before the first guest flip */
    capture_end(log, sizeof(log));
    CHECK(log[0] == 0);

    play_second();
    capture_begin();
    main_wait = "event queue wait";
    const uint64_t token = hook_begin();
    now += 2400;
    aln_boot_diag_wait_timeout(now, FLIP_QUEUE, 2400000, token);
    main_wait = NULL;
    capture_end(log, sizeof(log));
    CHECK(strstr(log, "FlipStall: report 1 of 2 at +") != NULL);
    CHECK(strstr(log, "the game's wait on flip event queue 0x40001 timed out after 2400 ms with no guest flip during it") != NULL);
    CHECK(strstr(log, "FlipStall: VideoOut flips 308, pending 1 (EOP 1), requests queued 0, last request 2412 ms ago\n") != NULL);
    CHECK(strstr(log, "BootDiag: in the last 2400 ms: 0 flip requests, 0 draws") != NULL);
    CHECK(strstr(log, "BootDiag:   'main' (host) in event queue wait") != NULL);
    CHECK(strstr(log, "FlipStall: end of report 1\n") != NULL);
    CHECK(count(log, "BootDiag: snapshot ") == 0);
    CHECK(lines(log) == 5);

    capture_begin();
    for (int i = 0; i < 3; ++i) {
        play_second();
        game_flip_wait(2400000, 0);
    }
    capture_end(log, sizeof(log));
    CHECK(count(log, "FlipStall: report 2 of 2") == 1 && strstr(log, "FlipStall: report 3") == NULL);
    CHECK(count(log, "FlipStall: end of report") == 1);
    aln_boot_diag_set_videoout_probe(NULL);
}

int main(void) {
    snprintf(root, sizeof(root), "%s", ALN_STALL_TEST_ROOT);
    if (!aln_test_root_safe(root, "stall-diag-tests", ALN_TEST_BUILD_DIR, ALN_SOURCE_DIR)) {
        printf("FAIL: unsafe test root, nothing deleted\n");
        return 2;
    }
#ifdef _WIN32
    compat_remove_tree(root);
    _putenv("ALN_BOOT_DIAGNOSTIC=1");
#else
    char command[700]; snprintf(command, sizeof(command), "rm -rf '%s'", root);
    if (system(command)) return 2;
    setenv("ALN_BOOT_DIAGNOSTIC", "1", 1);
#endif
    make_dir(root);
    snprintf(user_dir, sizeof(user_dir), "%s/user", root);
    snprintf(log_path, sizeof(log_path), "%s/log.txt", root);
    runtime_file_configure(root, user_dir);
    runtime_savedata_configure("CUSA00062");
    InitFn init = (InitFn)runtime_savedata_resolve("sceSaveDataInitialize3");
    save_mount = (MountFn)runtime_savedata_resolve("sceSaveDataMount");
    save_umount = (UmountFn)runtime_savedata_resolve("sceSaveDataUmount");
    if (!init || !save_mount || !save_umount || !aln_boot_diag_enabled()) {
        printf("FAIL: save data exports or the boot diagnostic missing\n");
        return 1;
    }
    CHECK(init(NULL) == 0);
    gpu.gpu_idle_ms = -1;
    gpu.pipeline_build_ms = -1;
    test_steady_hour_is_silent();
    test_without_gpu_probe();
    test_stall_inside_save_commit();
    test_stall_on_gpu_during_explosion();
    test_snapshots_bounded();
    hook_begin = aln_boot_diag_flips;
    test_flip_wait_timeout_reports_at_once();
    remove(log_path);
    printf("stall diag tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
