/* Focused tests of scePthreadCancel: a cancelled guest thread leaves every kind of blocking wait and can be joined. */
#include "runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

#define CANCELED ((void *)1)
#define ERR_PERM ((int32_t)0x80020001)
#define ERR_SRCH ((int32_t)0x80020003)
#define ERR_INVAL ((int32_t)0x80020016)
#define NORMAL_RESULT ((void *)42)

typedef void *(ABI *Entry)(void *);
typedef int32_t (ABI *CreateFn)(void **out, void *attr, Entry entry, void *arg, const char *name);
typedef int32_t (ABI *JoinFn)(void *thread, void **result);
typedef int32_t (ABI *CancelFn)(void *thread);
typedef int32_t (ABI *DetachFn)(void *thread);
typedef void *(ABI *SelfFn)(void);
typedef void (ABI *KeyDestructor)(void *value);
typedef int32_t (ABI *KeyCreateFn)(uint32_t *key, KeyDestructor destructor);
typedef int32_t (ABI *KeySetFn)(uint32_t key, void *value);
typedef int32_t (ABI *MutexInitFn)(void **mutex, void *attr, const char *name);
typedef int32_t (ABI *MutexFn)(void **mutex);
typedef int32_t (ABI *CondInitFn)(void **cond, void *attr, const char *name);
typedef int32_t (ABI *CondWaitFn)(void **cond, void **mutex);
typedef int32_t (ABI *SemaCreateFn)(uint32_t *out, const char *name, uint32_t attr, int32_t initial, int32_t maximum, const void *options);
typedef int32_t (ABI *SemaWaitFn)(uint32_t id, int32_t need, uint32_t *timeout);
typedef int32_t (ABI *SemaSignalFn)(uint32_t id, int32_t count);
typedef int32_t (ABI *UsleepFn)(uint32_t usec);
typedef int32_t (ABI *EventCreateFn)(void **out, const char *name, uint32_t attr, uint64_t init, const void *param);
typedef int32_t (ABI *EventWaitFn)(void *ef, uint64_t pattern, uint32_t mode, uint64_t *result, uint32_t *timeout);

static CreateFn create_thread;
static JoinFn join_thread;
static CancelFn cancel_thread;
static DetachFn detach_thread;
static SelfFn thread_self;
static KeyCreateFn key_create;
static KeySetFn key_set;
static MutexInitFn mutex_init;
static MutexFn mutex_lock;
static CondInitFn cond_init;
static CondWaitFn cond_wait;
static SemaCreateFn sema_create;
static SemaWaitFn sema_wait;
static SemaSignalFn sema_signal;
static UsleepFn usleep_guest;
static EventCreateFn event_create;
static EventWaitFn event_wait;

static void *resolve(const char *nid) {
    void *function = (void *)runtime_resolve(nid, 0);
    CHECK(function != NULL);
    return function;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void pause_ms(int ms) {
    struct timespec t = {0, (long)ms * 1000000L};
    nanosleep(&t, NULL);
}

static atomic_int started;
static void *cond_handle, *mutex_handle, *event_handle, *long_thread;
static uint32_t sema_id;

static void *ABI sleeper(void *arg) { (void)arg; atomic_fetch_add(&started, 1); usleep_guest(5000000); return NORMAL_RESULT; }
static void *ABI cond_waiter(void *arg) {
    (void)arg;
    mutex_lock(&mutex_handle);
    atomic_fetch_add(&started, 1);
    for (;;) cond_wait(&cond_handle, &mutex_handle);
}
static void *ABI sema_waiter(void *arg) { (void)arg; atomic_fetch_add(&started, 1); sema_wait(sema_id, 1, NULL); return NORMAL_RESULT; }
static void *ABI event_waiter(void *arg) {
    (void)arg;
    uint64_t bits = 0;
    atomic_fetch_add(&started, 1);
    event_wait(event_handle, 1, 0x21, &bits, NULL);
    return NORMAL_RESULT;
}
static void *joined_result;
static atomic_int join_status;
static void *ABI joiner(void *arg) {
    void *result = NULL;
    atomic_fetch_add(&started, 1);
    atomic_store(&join_status, join_thread(arg, &result));
    joined_result = result;
    return NORMAL_RESULT;
}
static atomic_int release_busy, busy_done;
static void *ABI busy(void *arg) {
    atomic_fetch_add(&started, 1);
    while (!atomic_load(&release_busy)) pause_ms(1);
    atomic_store(&busy_done, 1);
    if (arg) usleep_guest(1000);
    return NORMAL_RESULT;
}
static uint32_t tls_key;
static atomic_int destructor_calls;
static void *destructor_value;
static void ABI tls_destructor(void *value) { destructor_value = value; atomic_fetch_add(&destructor_calls, 1); }
static void *ABI tls_sleeper(void *arg) {
    CHECK(key_set(tls_key, arg) == 0);
    atomic_fetch_add(&started, 1);
    usleep_guest(5000000);
    return NORMAL_RESULT;
}
static void *ABI quick(void *arg) { return arg; }

static void *start(Entry entry, void *arg, const char *name) {
    void *thread = NULL;
    CHECK(create_thread(&thread, NULL, entry, arg, name) == 0 && thread != NULL);
    return thread;
}

static void wait_started(int count) {
    for (int i = 0; i < 200 && atomic_load(&started) < count; ++i) pause_ms(10);
    pause_ms(50);
}

static void expect_cancelled(void *thread, const char *what) {
    void *result = NORMAL_RESULT;
    const double begin = now();
    CHECK(cancel_thread(thread) == 0);
    CHECK(join_thread(thread, &result) == 0);
    if (result != CANCELED || now() - begin > 2.0) printf("  %s: result %p after %.2fs\n", what, result, now() - begin);
    CHECK(result == CANCELED);
    CHECK(now() - begin < 2.0);
}

static void wait_for(atomic_int *value, int expected) {
    for (int i = 0; i < 500 && atomic_load(value) != expected; ++i) pause_ms(10);
}

/* Finished but not joined: nothing to cancel, and the result stays for the join. */
static void test_finished_thread(void) {
    void *thread = start(quick, NORMAL_RESULT, "finished");
    pause_ms(100);
    CHECK(cancel_thread(thread) == ERR_SRCH);
    void *result = NULL;
    CHECK(join_thread(thread, &result) == 0 && result == NORMAL_RESULT);
    CHECK(join_thread(thread, &result) == ERR_INVAL);
    CHECK(detach_thread(thread) == ERR_INVAL);
    CHECK(cancel_thread(thread) == ERR_SRCH);
    CHECK(cancel_thread(thread_self()) == ERR_PERM);
}

/* The request returns at once while the target works and takes effect at its next cancellation point; a target that
 * ends without reaching one keeps its own result. */
static void test_busy_thread(void) {
    for (int reaches_point = 0; reaches_point < 2; ++reaches_point) {
        atomic_store(&started, 0);
        atomic_store(&release_busy, 0);
        atomic_store(&busy_done, 0);
        void *thread = start(busy, (void *)(uintptr_t)reaches_point, "busy");
        wait_started(1);
        const double begin = now();
        CHECK(cancel_thread(thread) == 0);
        CHECK(now() - begin < 0.5);
        pause_ms(100);
        CHECK(atomic_load(&busy_done) == 0);
        atomic_store(&release_busy, 1);
        void *result = NULL;
        CHECK(join_thread(thread, &result) == 0);
        CHECK(result == (reaches_point ? CANCELED : NORMAL_RESULT));
        CHECK(atomic_load(&busy_done) == 1);
    }
}

/* A join in progress owns the host thread: a detach is refused instead of releasing it twice (the join's
 * pthread_join then failed and stopped the process). */
static void test_detach_while_joining(void) {
    atomic_store(&started, 0);
    void *target = start(sleeper, NULL, "join-target");
    wait_started(1);
    atomic_store(&join_status, -1);
    joined_result = NULL;
    void *waiter = start(joiner, target, "join-waiter");
    wait_started(2);
    CHECK(detach_thread(target) == ERR_INVAL);
    CHECK(cancel_thread(target) == 0);
    void *result = NULL;
    CHECK(join_thread(waiter, &result) == 0 && result == NORMAL_RESULT);
    CHECK(atomic_load(&join_status) == 0 && joined_result == CANCELED);
    CHECK(detach_thread(target) == ERR_INVAL);
}

/* Detached after the request: it still leaves its sleep, runs its key destructor once and cannot be joined. */
static void test_detach_after_cancel_runs_key_destructors(void) {
    CHECK(key_create(&tls_key, tls_destructor) == 0);
    atomic_store(&started, 0);
    atomic_store(&destructor_calls, 0);
    destructor_value = NULL;
    void *thread = start(tls_sleeper, (void *)0x5eed, "tls");
    wait_started(1);
    const double begin = now();
    CHECK(cancel_thread(thread) == 0);
    CHECK(detach_thread(thread) == 0);
    CHECK(detach_thread(thread) == ERR_INVAL);
    CHECK(join_thread(thread, NULL) == ERR_INVAL);
    wait_for(&destructor_calls, 1);
    CHECK(atomic_load(&destructor_calls) == 1 && destructor_value == (void *)0x5eed);
    CHECK(now() - begin < 2.0);
    pause_ms(50);
    CHECK(atomic_load(&destructor_calls) == 1);
    CHECK(cancel_thread(thread) == ERR_SRCH);
}

static void *contended;
static atomic_int cancel_gate, cancel_errors;
static void *cancel_from_host(void *unused) {
    (void)unused;
    while (!atomic_load(&cancel_gate)) {}
    const int32_t r = cancel_thread(contended);
    if (r != 0 && r != ERR_SRCH) atomic_fetch_add(&cancel_errors, 1);
    return NULL;
}

static void test_concurrent_cancel(void) {
    atomic_store(&started, 0);
    atomic_store(&cancel_gate, 0);
    atomic_store(&cancel_errors, 0);
    contended = start(sleeper, NULL, "contended");
    wait_started(1);
    pthread_t cancellers[8];
    for (int i = 0; i < 8; ++i) pthread_create(&cancellers[i], NULL, cancel_from_host, NULL);
    atomic_store(&cancel_gate, 1);
    void *result = NULL;
    const double begin = now();
    CHECK(join_thread(contended, &result) == 0 && result == CANCELED);
    CHECK(now() - begin < 2.0);
    for (int i = 0; i < 8; ++i) pthread_join(cancellers[i], NULL);
    CHECK(atomic_load(&cancel_errors) == 0);
}

/* The process ends with a cancellation pending on one guest thread and another one still sleeping. */
#define SHUTDOWN_STATUS 7
static int shutdown_child(void) {
    atomic_store(&started, 0);
    void *cancelled = start(sleeper, NULL, "exit-cancelled");
    start(sleeper, NULL, "exit-running");
    wait_started(2);
    CHECK(cancel_thread(cancelled) == 0);
    runtime_exit(failures ? 1 : SHUTDOWN_STATUS);
}

/* ALN-VECBNJ: a guest thread blocked in sceKernelWaitEqueue (served by the GPU library) is named in the stall
 * snapshot's thread list, only while it waits; other imports pass through unchanged. */
typedef int32_t (ABI *WaitEqueueFn)(void *queue, void *events, int32_t count, int32_t *out, const uint32_t *timeout);
static atomic_int equeue_entered, equeue_release;
static WaitEqueueFn tracked_wait;
static int32_t ABI fake_wait_equeue(void *queue, void *events, int32_t count, int32_t *out, const uint32_t *timeout) {
    (void)events; (void)timeout;
    atomic_store(&equeue_entered, 1);
    wait_for(&equeue_release, 1);
    *out = count;
    return queue ? 0 : -1;
}
static void *ABI equeue_waiter(void *queue) {
    int32_t out = 0;
    const int32_t r = tracked_wait(queue, NULL, 1, &out, NULL);
    return r == 0 && out == 1 ? NORMAL_RESULT : NULL;
}
#include "test_root_guard.h"

static char diag_log[600];

static void thread_list(char *out, size_t size) {
    fflush(stdout);
    const int saved = dup(fileno(stdout));
    if (!freopen(diag_log, "w", stdout)) { out[0] = 0; return; }
    runtime_thread_diag_dump();
    fflush(stdout);
    dup2(saved, fileno(stdout));
    close(saved);
    out[0] = 0;
    FILE *f = fopen(diag_log, "rb");
    if (!f) return;
    out[fread(out, 1, size - 1, f)] = 0;
    fclose(f);
}
static void test_event_queue_wait_named(void) {
    CHECK(runtime_thread_track_import("1jfXLRVzisc#libkernel", 7) == 7);
    CHECK(runtime_thread_track_import("fzyMKs9kim0#libkernel", 0) == 0);
    tracked_wait = (WaitEqueueFn)runtime_thread_track_import("fzyMKs9kim0#libkernel", (uintptr_t)fake_wait_equeue);
    CHECK(tracked_wait != NULL && (uintptr_t)tracked_wait != (uintptr_t)fake_wait_equeue);
    runtime_thread_track_waits(1);
    void *thread = start(equeue_waiter, (void *)0x5eed, "EqueueWaiter");
    wait_for(&equeue_entered, 1);
    char list[16384];
    thread_list(list, sizeof(list));
    CHECK(strstr(list, "'EqueueWaiter' in event queue wait (0x5eed) for ") != NULL);
    atomic_store(&equeue_release, 1);
    void *result = NULL;
    CHECK(join_thread(thread, &result) == 0 && result == NORMAL_RESULT);
    thread_list(list, sizeof(list));
    CHECK(strstr(list, "'EqueueWaiter' in event queue wait") == NULL);
    runtime_thread_track_waits(0);
}

/* ALN-8EWF87: the stall report hears of a wait that ended in ETIMEDOUT with a timeout, with the token taken before it;
 * a delivered event, an error or a wait without a timeout is passed back untouched and reports nothing. */
#define FAKE_ETIMEDOUT ((int32_t)0x8002003c)
static int32_t ABI fake_timed_wait(void *queue, void *events, int32_t count, int32_t *out, const uint32_t *timeout) {
    (void)events; (void)count; (void)timeout;
    const uintptr_t kind = (uintptr_t)queue & 0xf;
    *out = kind == 1 ? 1 : 0;
    return kind == 1 ? 0 : kind == 2 ? FAKE_ETIMEDOUT : (int32_t)0x80020009;
}
static int begins, timeouts;
static int64_t timed_out_queue;
static uint32_t timed_out_us;
static uint64_t timed_out_token;
static uint64_t hook_begin(void) { return 100 + (uint64_t)++begins; }
static void hook_timed_out(int64_t queue, uint32_t timeout_us, uint64_t token) {
    ++timeouts;
    timed_out_queue = queue;
    timed_out_us = timeout_us;
    timed_out_token = token;
}
static void test_event_queue_timeout_hook(void) {
    WaitEqueueFn wait = (WaitEqueueFn)runtime_thread_track_import("fzyMKs9kim0#libkernel", (uintptr_t)fake_timed_wait);
    const uint32_t flip_timeout = 2400000, zero = 0;
    int32_t out = -1;
    CHECK(wait((void *)0x40002, NULL, 1, &out, &flip_timeout) == FAKE_ETIMEDOUT && out == 0);
    CHECK(begins == 0 && timeouts == 0);
    runtime_thread_set_equeue_timeout_hook(hook_begin, hook_timed_out);
    CHECK(wait((void *)0x40001, NULL, 1, &out, &flip_timeout) == 0 && out == 1);
    CHECK(wait((void *)0x40003, NULL, 1, &out, &flip_timeout) == (int32_t)0x80020009);
    CHECK(wait((void *)0x40002, NULL, 1, &out, NULL) == FAKE_ETIMEDOUT);
    CHECK(wait((void *)0x40002, NULL, 1, &out, &zero) == FAKE_ETIMEDOUT);
    CHECK(timeouts == 0);
    CHECK(wait((void *)0x40002, NULL, 1, &out, &flip_timeout) == FAKE_ETIMEDOUT && out == 0);
    CHECK(timeouts == 1 && timed_out_queue == 0x40002 && timed_out_us == flip_timeout && timed_out_token == 105);
    runtime_thread_set_equeue_timeout_hook(NULL, NULL);
    CHECK(wait((void *)0x40002, NULL, 1, &out, &flip_timeout) == FAKE_ETIMEDOUT);
    CHECK(timeouts == 1 && begins == 5);
    runtime_thread_track_import("fzyMKs9kim0#libkernel", (uintptr_t)fake_wait_equeue);
}

static void test_cancel_during_shutdown(const char *self) {
    char command[1200];
#ifdef _WIN32
    snprintf(command, sizeof(command), "\"\"%s\" --shutdown-child\"", self);
#else
    snprintf(command, sizeof(command), "\"%s\" --shutdown-child", self);
#endif
    const double begin = now();
    int status = system(command);
#ifndef _WIN32
    status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    CHECK(status == SHUTDOWN_STATUS);
    CHECK(now() - begin < 3.0);
}

int main(int argc, char **argv) {
    runtime_start(1);
    create_thread = (CreateFn)resolve("6UgtwV+0zb4#libkernel");
    join_thread = (JoinFn)resolve("onNY9Byn-W8#libkernel");
    cancel_thread = (CancelFn)resolve("qBDmpCyGssE#libkernel");
    detach_thread = (DetachFn)resolve("4qGrR6eoP9Y#libkernel");
    thread_self = (SelfFn)resolve("aI+OeCz8xrQ#libkernel");
    key_create = (KeyCreateFn)resolve("geDaqgH9lTg#libkernel");
    key_set = (KeySetFn)resolve("+BzXYkqYeLE#libkernel");
    mutex_init = (MutexInitFn)resolve("cmo1RIYva9o#libkernel");
    mutex_lock = (MutexFn)resolve("9UK1vLZQft4#libkernel");
    cond_init = (CondInitFn)resolve("2Tb92quprl0#libkernel");
    cond_wait = (CondWaitFn)resolve("WKAXJ4XBPQ4#libkernel");
    sema_create = (SemaCreateFn)resolve("188x57JYp0g#libkernel");
    sema_wait = (SemaWaitFn)resolve("Zxa0VhQVTsk#libkernel");
    sema_signal = (SemaSignalFn)resolve("4czppHBiriw#libkernel");
    usleep_guest = (UsleepFn)resolve("1jfXLRVzisc#libkernel");
    event_create = (EventCreateFn)resolve("BpFoboUJoZU#libkernel");
    event_wait = (EventWaitFn)resolve("JTvBflhYazQ#libkernel");
    if (failures) return 1;
    if (argc == 2 && !strcmp(argv[1], "--shutdown-child")) return shutdown_child();
    AlnTestTemp fixture;
    if (!aln_test_temp_create(&fixture, "aln-thread-cancel", ALN_SOURCE_DIR)) {
        puts("FAIL: could not create temporary fixture");
        return 2;
    }
    snprintf(diag_log, sizeof(diag_log), "%s/diag.txt", fixture.path);

    CHECK(mutex_init(&mutex_handle, NULL, "m") == 0);
    CHECK(cond_init(&cond_handle, NULL, "c") == 0);
    CHECK(sema_create(&sema_id, "s", 1, 0, 10, NULL) == 0);
    CHECK(event_create(&event_handle, "e", 0x21, 0, NULL) == 0);

    void *quick_thread = start(quick, NORMAL_RESULT, "quick");
    void *quick_result = NULL;
    CHECK(join_thread(quick_thread, &quick_result) == 0 && quick_result == NORMAL_RESULT);
    CHECK(cancel_thread(quick_thread) == ERR_SRCH);
    CHECK(cancel_thread((void *)0x1234) == ERR_SRCH);

    atomic_store(&started, 0);
    void *thread = start(sleeper, NULL, "sleeper");
    wait_started(1);
    CHECK(cancel_thread(thread) == 0);
    CHECK(cancel_thread(thread) == 0);
    void *result = NULL;
    CHECK(join_thread(thread, &result) == 0 && result == CANCELED);

    atomic_store(&started, 0);
    thread = start(cond_waiter, NULL, "cond");
    wait_started(1);
    expect_cancelled(thread, "condition wait");

    atomic_store(&started, 0);
    thread = start(sema_waiter, NULL, "sema");
    wait_started(1);
    expect_cancelled(thread, "semaphore wait");

    /* The cancelled waiter left the queue: the next signal is kept for the next waiter. */
    CHECK(sema_signal(sema_id, 1) == 0);
    uint32_t timeout = 100000;
    CHECK(sema_wait(sema_id, 1, &timeout) == 0);

    atomic_store(&started, 0);
    thread = start(event_waiter, NULL, "event");
    wait_started(1);
    expect_cancelled(thread, "event flag wait");

    atomic_store(&started, 0);
    long_thread = start(sleeper, NULL, "target");
    wait_started(1);
    void *join_waiter = start(joiner, long_thread, "joiner");
    wait_started(2);
    expect_cancelled(join_waiter, "join");
    expect_cancelled(long_thread, "joined thread");

    atomic_store(&started, 0);
    thread = start(sleeper, NULL, "uncancelled");
    wait_started(1);
    CHECK(cancel_thread(thread) == 0);
    CHECK(join_thread(thread, &result) == 0 && result == CANCELED);

    test_finished_thread();
    test_busy_thread();
    test_detach_while_joining();
    test_detach_after_cancel_runs_key_destructors();
    test_concurrent_cancel();
    test_event_queue_wait_named();
    test_event_queue_timeout_hook();
    test_cancel_during_shutdown(argv[0]);
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
