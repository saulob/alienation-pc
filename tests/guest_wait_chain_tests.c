/* ALN-EXMWMN: the report's freeze rebuilt from the game's render script scheduler on the production guest threads and
 * semaphores, created in the game's order so the IDs match the log: main waits on 3 for the dispatcher, the dispatcher
 * on 5 for job completions, idle workers on 1. One worker never finishes its job; the stall snapshot must name every
 * link and stay bounded. */
#include "runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

#define ERR(n) ((int32_t)(UINT32_C(0x80020000) | (n)))
#define CANCELED ((void *)1)
#define FAULT_ADDRESS 0x10f6001000ull

typedef void *(ABI *Entry)(void *);
typedef int32_t (ABI *CreateFn)(void **out, void *attr, Entry entry, void *arg, const char *name);
typedef int32_t (ABI *JoinFn)(void *thread, void **result);
typedef int32_t (ABI *CancelFn)(void *thread);
typedef int32_t (ABI *SemaCreateFn)(uint32_t *out, const char *name, uint32_t attr, int32_t initial, int32_t maximum, const void *options);
typedef int32_t (ABI *SemaWaitFn)(uint32_t id, int32_t need, uint32_t *timeout);
typedef int32_t (ABI *SemaSignalFn)(uint32_t id, int32_t count);
typedef int32_t (ABI *SemaPollFn)(uint32_t id, int32_t need);
typedef int32_t (ABI *SemaCancelFn)(uint32_t id, int32_t count, int32_t *waiters);
typedef int32_t (ABI *SemaDeleteFn)(uint32_t id);

static CreateFn create_thread;
static JoinFn join_thread;
static CancelFn cancel_thread;
static SemaCreateFn sema_create;
static SemaWaitFn sema_wait;
static SemaSignalFn sema_signal;
static SemaPollFn sema_poll;
static SemaCancelFn sema_cancel;
static SemaDeleteFn sema_delete;

static void *resolve(const char *nid) {
    void *function = (void *)runtime_resolve(nid, 0);
    CHECK(function != NULL);
    return function;
}
static void pause_ms(int ms) {
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
static int wait_until(int (*ready)(void), int limit_ms) {
    for (int waited = 0; waited < limit_ms; ++waited) {
        if (ready()) return 1;
        pause_ms(1);
    }
    return ready();
}
static void *start(Entry entry, void *arg, const char *name) {
    void *thread = NULL;
    CHECK(create_thread(&thread, NULL, entry, arg, name) == 0 && thread != NULL);
    return thread;
}

#include "test_root_guard.h"

static char diag_log[600];

static void snapshot(char *out, size_t size) {
    fflush(stdout);
    const int saved = dup(fileno(stdout));
    if (!freopen(diag_log, "w", stdout)) { out[0] = 0; return; }
    runtime_thread_diag_dump();
    runtime_sema_diag_dump();
    fflush(stdout);
    dup2(saved, fileno(stdout));
    close(saved);
    out[0] = 0;
    FILE *f = fopen(diag_log, "rb");
    if (!f) return;
    size_t n = fread(out, 1, size - 1, f), kept = 0;
    fclose(f);
    for (size_t i = 0; i < n; ++i)
        if (out[i] != '\r') out[kept++] = out[i];
    out[kept] = 0;
}
static int count(const char *text, const char *needle) {
    int found = 0;
    for (const char *at = text; (at = strstr(at, needle)); at += strlen(needle)) ++found;
    return found;
}
static long number_after(const char *text, const char *prefix) {
    const char *at = strstr(text, prefix);
    return at ? strtol(at + strlen(prefix), NULL, 10) : -1;
}

/* The scheduler: semaphores 1 to 5 as the game creates them (attr 2, initial 0, max 0xffff), threads as it names them. */
enum { WORKERS = 4, JOBS = 4 };
enum { JOB_NORMAL, JOB_STUCK_IN_GPU_FAULT, JOB_STUCK_IN_GUEST_CODE };
static uint32_t jobs_sema, unused_sema, done_sema, kick_sema, completion_sema;
static atomic_int job_kinds[JOBS], next_job, frames_done, frames_allowed, stop, release_job, stuck_entered;
static int frames_wanted;

static void *ABI worker(void *arg) {
    (void)arg;
    for (;;) {
        if (sema_wait(jobs_sema, 1, NULL)) return NULL;
        if (atomic_load(&stop)) return NULL;
        const int kind = atomic_load(&job_kinds[atomic_fetch_add(&next_job, 1) % JOBS]);
        if (kind == JOB_STUCK_IN_GPU_FAULT) runtime_thread_fault_enter(FAULT_ADDRESS, 0);
        if (kind != JOB_NORMAL) {
            atomic_store(&stuck_entered, 1);
            while (!atomic_load(&release_job)) pause_ms(1);
        }
        if (kind == JOB_STUCK_IN_GPU_FAULT) runtime_thread_fault_leave();
        sema_signal(completion_sema, 1);
    }
}
static void *ABI dispatcher(void *arg) {
    (void)arg;
    for (;;) {
        if (sema_wait(kick_sema, 1, NULL) || atomic_load(&stop)) return NULL;
        sema_signal(jobs_sema, JOBS);
        for (int i = 0; i < JOBS; ++i) sema_wait(completion_sema, 1, NULL);
        sema_signal(done_sema, 1);
    }
}
static void *ABI main_frames(void *arg) {
    (void)arg;
    for (int frame = 0; frame < frames_wanted; ++frame) {
        while (atomic_load(&frames_allowed) <= frame) pause_ms(1);
        sema_signal(kick_sema, 1);
        if (sema_wait(done_sema, 1, NULL)) return NULL;
        atomic_fetch_add(&frames_done, 1);
    }
    return (void *)42;
}

static int stalled(void) {
    return atomic_load(&stuck_entered) && runtime_sema_waiters(done_sema) == 1 && runtime_sema_waiters(completion_sema) == 1 &&
           runtime_sema_waiters(jobs_sema) == WORKERS - 1;
}
static int first_frame_done(void) { return atomic_load(&frames_done) >= 1; }
static int all_frames_done(void) { return atomic_load(&frames_done) >= frames_wanted; }
static int workers_idle(void) { return runtime_sema_waiters(jobs_sema) == WORKERS && runtime_sema_waiters(kick_sema) == 1; }

static void *workers[WORKERS], *dispatch_thread;
static void start_scheduler(void) {
    CHECK(sema_create(&jobs_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    CHECK(sema_create(&unused_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    CHECK(sema_create(&done_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    CHECK(sema_create(&kick_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    CHECK(sema_create(&completion_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    CHECK(jobs_sema == 1 && done_sema == 3 && kick_sema == 4 && completion_sema == 5);
    for (int i = 0; i < WORKERS; ++i) workers[i] = start(worker, NULL, "Render_Script_Worker");
    dispatch_thread = start(dispatcher, NULL, "Render_Script_Dispatch_Thread");
}
static void stop_scheduler(void) {
    CHECK(wait_until(workers_idle, 2000));
    atomic_store(&stop, 1);
    sema_signal(jobs_sema, WORKERS);
    sema_signal(kick_sema, 1);
    for (int i = 0; i < WORKERS; ++i) CHECK(join_thread(workers[i], NULL) == 0);
    CHECK(join_thread(dispatch_thread, NULL) == 0);
}

/* A frame with one job that does not finish: first inside the GPU cache's fault handler, then in plain guest code. */
static void run_stalled_frame(int stuck_kind, char *log, size_t size) {
    for (int i = 0; i < JOBS; ++i) atomic_store(&job_kinds[i], JOB_NORMAL);
    atomic_store(&frames_done, 0);
    atomic_store(&frames_allowed, 1);
    atomic_store(&release_job, 0);
    atomic_store(&stuck_entered, 0);
    frames_wanted = 3;
    void *frames = start(main_frames, NULL, "main");
    CHECK(wait_until(first_frame_done, 2000));
    CHECK(wait_until(workers_idle, 2000));
    atomic_store(&job_kinds[2], stuck_kind);
    atomic_store(&next_job, 0);
    atomic_store(&frames_allowed, frames_wanted);
    CHECK(wait_until(stalled, 2000));
    pause_ms(40);
    snapshot(log, size);
    CHECK(atomic_load(&frames_done) == 1);
    for (int i = 0; i < JOBS; ++i) atomic_store(&job_kinds[i], JOB_NORMAL);
    atomic_store(&release_job, 1);
    CHECK(wait_until(all_frames_done, 2000));
    void *result = NULL;
    CHECK(join_thread(frames, &result) == 0 && result == (void *)42);
}

static void test_report_chain_in_gpu_fault(void) {
    char log[16384];
    run_stalled_frame(JOB_STUCK_IN_GPU_FAULT, log, sizeof(log));
    CHECK(strstr(log, "BootDiag:   'main' in semaphore wait (0x3) for ") != NULL);
    CHECK(strstr(log, "BootDiag:   'Render_Script_Dispatch_Thread' in semaphore wait (0x5) for ") != NULL);
    CHECK(count(log, "BootDiag:   'Render_Script_Worker' in semaphore wait (0x1) for ") == WORKERS - 1);
    CHECK(strstr(log, "BootDiag:   'Render_Script_Worker' in a GPU memory read fault (0x10f6001000) for ") != NULL);
    CHECK(number_after(log, "in a GPU memory read fault (0x10f6001000) for ") >= 30);
    CHECK(strstr(log, "'Render_Script_Worker' running") == NULL);
    CHECK(strstr(log, "BootDiag:   semaphore 3: count 0/65535, 1 waiting, first needs 1 for ") != NULL);
    CHECK(number_after(log, "BootDiag:   semaphore 3: count 0/65535, 1 waiting, first needs 1 for ") >= 30);
    CHECK(strstr(log, "BootDiag:   semaphore 5: count 0/65535, 1 waiting, first needs 1 for ") != NULL);
    CHECK(strstr(log, "BootDiag:   semaphore 1: count 0/65535, 3 waiting, first needs 1 for ") != NULL);
    const char *sema3 = strstr(log, "BootDiag:   semaphore 3:");
    CHECK(sema3 && strstr(sema3, "; last signal ") != NULL && strstr(sema3, " ms ago, last acquire ") != NULL);
    CHECK(count(log, "\n") <= 20);
}

static void test_report_chain_in_guest_code(void) {
    char log[16384];
    run_stalled_frame(JOB_STUCK_IN_GUEST_CODE, log, sizeof(log));
    CHECK(strstr(log, "BootDiag:   'main' in semaphore wait (0x3) for ") != NULL);
    CHECK(strstr(log, "BootDiag:   'Render_Script_Dispatch_Thread' in semaphore wait (0x5) for ") != NULL);
    CHECK(strstr(log, "BootDiag:   'Render_Script_Worker' running or in an untracked call for ") != NULL);
    CHECK(number_after(log, "'Render_Script_Worker' running or in an untracked call for ") >= 30);
    CHECK(strstr(log, "GPU memory") == NULL);
}

/* After the job completes, frames resume and no thread is left marked. */
static void test_resumed_frames_leave_no_marks(void) {
    char log[16384];
    CHECK(wait_until(workers_idle, 2000));
    snapshot(log, sizeof(log));
    CHECK(strstr(log, "GPU memory") == NULL);
    CHECK(count(log, "'Render_Script_Worker' in semaphore wait (0x1)") == WORKERS);
    CHECK(strstr(log, "'Render_Script_Dispatch_Thread' in semaphore wait (0x4)") != NULL);
    CHECK(strstr(log, "semaphore 3:") == NULL && strstr(log, "semaphore 5:") == NULL);
}

/* A long session: hundreds of finished save threads never push the oldest live thread out of the list, and the list
 * stays a few lines. */
static void *ABI save_job(void *arg) { return arg; }
static uint32_t long_wait_sema;
static void *ABI oldest_live(void *arg) { (void)arg; return sema_wait(long_wait_sema, 1, NULL) == 0 ? (void *)42 : NULL; }
static int oldest_waiting(void) { return runtime_sema_waiters(long_wait_sema) == 1; }
static void test_long_session_keeps_live_threads(void) {
    CHECK(sema_create(&long_wait_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    void *oldest = start(oldest_live, NULL, "Oldest live thread");
    CHECK(wait_until(oldest_waiting, 2000));
    void *unjoined = start(save_job, NULL, "Orbis save thread");
    for (int i = 0; i < 260; ++i) {
        void *t = start(save_job, NULL, "Orbis save thread");
        CHECK(join_thread(t, NULL) == 0);
    }
    pause_ms(20);
    char log[65536];
    snapshot(log, sizeof(log));
    CHECK(strstr(log, "BootDiag:   'Oldest live thread' in semaphore wait (0x") != NULL);
    CHECK(strstr(log, "'Orbis save thread' finished") == NULL);
    CHECK(count(log, "BootDiag:   finished:") == 1);
    CHECK(strstr(log, " 261 'Orbis save thread',") != NULL);
    CHECK(strstr(log, " 1 neither\n") != NULL);
    CHECK(count(log, "\n") <= 20);
    CHECK(sema_signal(long_wait_sema, 1) == 0);
    void *result = NULL;
    CHECK(join_thread(oldest, &result) == 0 && result == (void *)42);
    CHECK(join_thread(unjoined, NULL) == 0);
}

/* The production semaphore contract the chain relies on. */
static atomic_int wake_order[3], woken;
static uint32_t fifo_sema;
static void *ABI fifo_waiter(void *arg) {
    if (sema_wait(fifo_sema, 1, NULL) == 0) atomic_store(&wake_order[atomic_fetch_add(&woken, 1)], (int)(intptr_t)arg);
    return NULL;
}
static int waiter_count_target;
static int fifo_waiters_ready(void) { return (int)runtime_sema_waiters(fifo_sema) == waiter_count_target; }
static int one_woken(void) { return atomic_load(&woken) == waiter_count_target; }

#define ROUNDS 2000
#define PRODUCERS 4
static uint32_t stress_sema;
static atomic_int consumed;
static void *producer(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; ++i) sema_signal(stress_sema, 1);
    return NULL;
}
static void *ABI consumer(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; ++i)
        if (sema_wait(stress_sema, 1, NULL) == 0) atomic_fetch_add(&consumed, 1);
    return NULL;
}
static int all_consumed(void) { return atomic_load(&consumed) == PRODUCERS * ROUNDS; }

static uint32_t gone_sema;
static atomic_int gone_result;
static void *ABI gone_waiter(void *arg) { (void)arg; atomic_store(&gone_result, sema_wait(gone_sema, 1, NULL)); return NULL; }
static int gone_waiting(void) { return runtime_sema_waiters(gone_sema) == 1; }

static void test_semaphore_contract(void) {
    uint32_t id = 0, timeout = 1000;
    CHECK(sema_wait(9999, 1, NULL) == ERR(3) && sema_signal(9999, 1) == ERR(3) && sema_poll(9999, 1) == ERR(3));
    CHECK(sema_create(&id, "semaphore", 2, 0, 4, NULL) == 0);
    CHECK(sema_wait(id, 0, NULL) == ERR(22) && sema_wait(id, 5, NULL) == ERR(22));
    CHECK(sema_signal(id, 5) == ERR(22) && sema_signal(id, 0) == ERR(22));
    CHECK(sema_poll(id, 1) == ERR(16));
    CHECK(sema_wait(id, 1, &timeout) == ERR(60) && timeout == 0);
    CHECK(sema_signal(id, 2) == 0 && sema_poll(id, 2) == 0 && sema_poll(id, 1) == ERR(16));

    /* Waiters are served in arrival order, one token each. */
    CHECK(sema_create(&fifo_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    void *fifo[3];
    for (int i = 0; i < 3; ++i) {
        fifo[i] = start(fifo_waiter, (void *)(intptr_t)(i + 1), "FIFO waiter");
        waiter_count_target = i + 1;
        CHECK(wait_until(fifo_waiters_ready, 2000));
    }
    for (int i = 0; i < 3; ++i) {
        CHECK(sema_signal(fifo_sema, 1) == 0);
        waiter_count_target = i + 1;
        CHECK(wait_until(one_woken, 2000));
    }
    for (int i = 0; i < 3; ++i) CHECK(join_thread(fifo[i], NULL) == 0);
    CHECK(atomic_load(&wake_order[0]) == 1 && atomic_load(&wake_order[1]) == 2 && atomic_load(&wake_order[2]) == 3);

    /* Concurrent signals and waits lose no wakeup. */
    CHECK(sema_create(&stress_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    void *consumers[PRODUCERS];
    pthread_t producers[PRODUCERS];
    for (int i = 0; i < PRODUCERS; ++i) consumers[i] = start(consumer, NULL, "Consumer");
    for (int i = 0; i < PRODUCERS; ++i) pthread_create(&producers[i], NULL, producer, NULL);
    for (int i = 0; i < PRODUCERS; ++i) pthread_join(producers[i], NULL);
    CHECK(wait_until(all_consumed, 5000));
    for (int i = 0; i < PRODUCERS; ++i) CHECK(join_thread(consumers[i], NULL) == 0);
    CHECK(sema_poll(stress_sema, 1) == ERR(16));

    /* A cancelled waiter leaves the queue and the next token stays for the next waiter. */
    CHECK(sema_create(&gone_sema, "semaphore", 2, 0, 0xffff, NULL) == 0);
    void *cancelled = start(gone_waiter, NULL, "Cancelled waiter");
    CHECK(wait_until(gone_waiting, 2000));
    void *result = NULL;
    CHECK(cancel_thread(cancelled) == 0 && join_thread(cancelled, &result) == 0 && result == CANCELED);
    CHECK(runtime_sema_waiters(gone_sema) == 0);
    CHECK(sema_signal(gone_sema, 1) == 0 && sema_poll(gone_sema, 1) == 0);

    /* sceKernelCancelSema and a deletion release every waiter with their own errors. */
    void *waiter = start(gone_waiter, NULL, "Waiter");
    CHECK(wait_until(gone_waiting, 2000));
    int32_t released = -1;
    CHECK(sema_cancel(gone_sema, 0, &released) == 0 && released == 1);
    CHECK(join_thread(waiter, NULL) == 0 && atomic_load(&gone_result) == ERR(85));
    waiter = start(gone_waiter, NULL, "Waiter");
    CHECK(wait_until(gone_waiting, 2000));
    CHECK(sema_delete(gone_sema) == 0);
    CHECK(join_thread(waiter, NULL) == 0 && atomic_load(&gone_result) == ERR(13));
    CHECK(sema_signal(gone_sema, 1) == ERR(3) && sema_delete(gone_sema) == ERR(3));
}

/* The fault mark nests, is ignored on host threads and while waits are not tracked. */
static atomic_int mark_step;
static void *ABI nested_faults(void *arg) {
    (void)arg;
    runtime_thread_fault_enter(0x2000, 1);
    runtime_thread_fault_enter(0x3000, 0);
    runtime_thread_fault_leave();
    atomic_store(&mark_step, 1);
    while (atomic_load(&mark_step) == 1) pause_ms(1);
    runtime_thread_fault_leave();
    runtime_thread_fault_leave();
    atomic_store(&mark_step, 3);
    while (atomic_load(&mark_step) == 3) pause_ms(1);
    return NULL;
}
static int mark_at_1(void) { return atomic_load(&mark_step) == 1; }
static int mark_at_3(void) { return atomic_load(&mark_step) == 3; }
static void test_fault_mark_nesting(void) {
    char log[16384];
    runtime_thread_fault_leave();
    void *t = start(nested_faults, NULL, "Nested faults");
    CHECK(wait_until(mark_at_1, 2000));
    snapshot(log, sizeof(log));
    CHECK(strstr(log, "'Nested faults' in a GPU memory write fault (0x2000) for ") != NULL);
    atomic_store(&mark_step, 2);
    CHECK(wait_until(mark_at_3, 2000));
    snapshot(log, sizeof(log));
    CHECK(strstr(log, "'Nested faults' running or in an untracked call for ") != NULL);
    atomic_store(&mark_step, 4);
    CHECK(join_thread(t, NULL) == 0);

    runtime_thread_track_waits(0);
    atomic_store(&mark_step, 0);
    t = start(nested_faults, NULL, "Untracked faults");
    CHECK(wait_until(mark_at_1, 2000));
    runtime_thread_track_waits(1);
    snapshot(log, sizeof(log));
    CHECK(strstr(log, "'Untracked faults' running or in an untracked call\n") != NULL);
    atomic_store(&mark_step, 2);
    CHECK(wait_until(mark_at_3, 2000));
    atomic_store(&mark_step, 4);
    CHECK(join_thread(t, NULL) == 0);
}

int main(void) {
    runtime_start(1);
    create_thread = (CreateFn)resolve("6UgtwV+0zb4#libkernel");
    join_thread = (JoinFn)resolve("onNY9Byn-W8#libkernel");
    cancel_thread = (CancelFn)resolve("qBDmpCyGssE#libkernel");
    sema_create = (SemaCreateFn)resolve("188x57JYp0g#libkernel");
    sema_wait = (SemaWaitFn)resolve("Zxa0VhQVTsk#libkernel");
    sema_signal = (SemaSignalFn)resolve("4czppHBiriw#libkernel");
    sema_poll = (SemaPollFn)resolve("12wOHk8ywb0#libkernel");
    sema_cancel = (SemaCancelFn)resolve("4DM06U2BNEY#libkernel");
    sema_delete = (SemaDeleteFn)resolve("R1Jvn8bSCW8#libkernel");
    if (failures) return 1;
    AlnTestTemp fixture;
    if (!aln_test_temp_create(&fixture, "aln-guest-wait", ALN_SOURCE_DIR)) {
        puts("FAIL: could not create temporary fixture");
        return 2;
    }
    snprintf(diag_log, sizeof(diag_log), "%s/diag.txt", fixture.path);
    runtime_thread_track_waits(1);

    start_scheduler();
    test_report_chain_in_gpu_fault();
    test_report_chain_in_guest_code();
    test_resumed_frames_leave_no_marks();
    stop_scheduler();
    test_long_session_keeps_live_threads();
    test_semaphore_contract();
    test_fault_mark_nesting();
    runtime_thread_track_waits(0);
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    printf("guest wait chain tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
