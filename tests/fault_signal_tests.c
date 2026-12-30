/* The POSIX fault handler's ending, in crashing child processes: one report in the session log, then the process ends by
 * its own signal (so the system's core dump policy applies), never by a loop, a hang or an exit status. Linux only. */
#define _GNU_SOURCE
#include "fault_signal.h"
#include "runtime_log.h"
#include "startup_phase.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
static int checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { printf("FAILED: %s (line %d)\n", #condition, __LINE__); ++failures; } } while (0)

static const char *mode = "";
static char *volatile guarded_page;

static void say(const char *text) {
    const ssize_t written = write(2, text, strlen(text));
    (void)written;
}

/* The loader's handler without the game: a fault it can resolve returns; any other is reported once and ends. */
static void handler(int sig, siginfo_t *info, void *context) {
    char *page = guarded_page;
    if (page && sig == SIGSEGV && (char *)info->si_addr == page) {
        mprotect(page, 4096, PROT_READ | PROT_WRITE);
        guarded_page = NULL;
        say("Test: recovered\n");
        return;
    }
    if (!aln_fault_begin()) {
        say("Test: fault inside the report\n");
        runtime_log_drain();
        aln_fault_end(sig);
    }
    runtime_log_mark_crash();
    char line[] = "Test: report signal 00\n";
    line[20] = (char)('0' + sig / 10);
    line[21] = (char)('0' + sig % 10);
    say(line);
    aln_fault_write_header(2, sig, info);
    aln_fault_write_context(2);
    aln_fault_write_thread(2);
    aln_fault_write_registers(2, context);
    aln_fault_write_stack(2, context);
    if (!strcmp(mode, "deadline")) {
        /* The rest of a report that cannot finish ends by the original signal, not by a hang. */
        aln_fault_arm_deadline(sig, 1, runtime_log_drain_brief);
        for (;;) pause();
    }
    if (!strcmp(mode, "nested")) {
        /* Another fault signal while this one is reported enters the handler again; the same one is blocked here. */
        volatile int one = 1, zero = 0, quotient;
        quotient = one / zero;
        (void)quotient;
    }
    if (!strcmp(mode, "nested_same")) {
        runtime_log_drain();
        *(volatile int *)8 = 1;
    }
    if (!strcmp(mode, "concurrent")) {
        const struct timespec wait = {0, 300000000};
        nanosleep(&wait, NULL);
    }
    runtime_log_drain();
    aln_fault_end(sig);
}

/* What the loader did before: the report, then an exit status. Kept here only to show what it cost. */
static void legacy_handler(int sig, siginfo_t *info, void *context) {
    (void)info;
    (void)context;
    say("Test: legacy report\n");
    runtime_log_drain();
    _exit(128 + sig);
}

static pthread_barrier_t together;

static void *fault_together(void *unused) {
    (void)unused;
    pthread_barrier_wait(&together);
    *(volatile int *)16 = 1;
    return NULL;
}

static int run_child(const char *which, const char *dir, long core_limit) {
    mode = which;
    const int null = open("/dev/null", O_WRONLY);
    if (null < 0 || dup2(null, 1) < 0) return 90;
    char path[4200];
    if (chdir(dir) || !runtime_log_start(dir, NULL, path, sizeof(path))) return 90;
    const struct rlimit limit = {(rlim_t)core_limit, (rlim_t)core_limit};
    if (setrlimit(RLIMIT_CORE, &limit)) return 90;
    if (!strcmp(which, "legacy")) {
        struct sigaction legacy = {0};
        legacy.sa_sigaction = legacy_handler;
        legacy.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &legacy, NULL);
    } else if (!aln_fault_install(handler) || !aln_fault_install(handler)) {
        return 91;
    }
    aln_startup_phase("launcher running");
    aln_checkpoint_note("Launcher: shown");

    if (!strcmp(which, "segv") || !strcmp(which, "segv_core") || !strcmp(which, "nested") || !strcmp(which, "nested_same") ||
        !strcmp(which, "deadline") || !strcmp(which, "legacy"))
        *(volatile int *)0 = 1;
    if (!strcmp(which, "bus")) {
        const int file = memfd_create("aln-fault-signal", 0);
        volatile char *mapped = mmap(NULL, 4096, PROT_READ, MAP_SHARED, file, 0);
        if (mapped == MAP_FAILED) return 93;
        return mapped[0];
    }
    if (!strcmp(which, "ill")) __builtin_trap();
    if (!strcmp(which, "fpe")) {
        /* Clang folds 1 / x into a compare without a division; a volatile dividend keeps the idiv. */
        volatile int one = 1, zero = 0;
        return one / zero;
    }
    if (!strcmp(which, "raised")) raise(SIGSEGV);
    if (!strcmp(which, "recover")) {
        char *page = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page == MAP_FAILED) return 93;
        guarded_page = page;
        page[0] = 7;
        if (page[0] != 7) return 94;
        say("Test: continued after the recovered fault\n");
        *(volatile int *)0 = 1;
    }
    if (!strcmp(which, "concurrent")) {
        pthread_t threads[2];
        pthread_barrier_init(&together, NULL, 2);
        for (int i = 0; i < 2; ++i) pthread_create(&threads[i], NULL, fault_together, NULL);
        for (int i = 0; i < 2; ++i) pthread_join(threads[i], NULL);
    }
    return 92;
}

static char *read_log(const char *dir) {
    char path[4300];
    snprintf(path, sizeof(path), "%s/alienation_001.log", dir);
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    static char text[65536];
    const size_t used = fread(text, 1, sizeof(text) - 1, file);
    text[used] = 0;
    fclose(file);
    return text;
}

static int count_of(const char *text, const char *needle) {
    int count = 0;
    for (const char *at = text; (at = strstr(at, needle)); at += strlen(needle)) ++count;
    return count;
}

/* Core files of a plain core_pattern land in the child's own folder; any other pattern goes elsewhere, so none is made. */
static int core_files_stay_local(char *pattern, size_t size) {
    FILE *file = fopen("/proc/sys/kernel/core_pattern", "r");
    if (!file) return 0;
    const int read = fgets(pattern, (int)size, file) != NULL;
    fclose(file);
    if (!read) return 0;
    pattern[strcspn(pattern, "\n")] = 0;
    return pattern[0] && pattern[0] != '|' && !strchr(pattern, '/');
}

#include "test_root_guard.h"

typedef struct {
    const char *mode;
    int signal;
    int reports;
    const char *const *expect;
} Case;

static int run_case(const char *self, const Case *test, long core_limit, int *core_dumped) {
    AlnTestTemp fixture;
    if (!aln_test_temp_create(&fixture, "aln-fault-signal", ALN_SOURCE_DIR)) {
        printf("FAIL: %s: no temporary folder\n", test->mode);
        ++failures;
        return 0;
    }
    const char *dir = fixture.path;
    char limit_text[32];
    snprintf(limit_text, sizeof(limit_text), "%ld", core_limit);
    const pid_t child = fork();
    if (child == 0) {
        execl(self, self, "--child", test->mode, dir, limit_text, (char *)NULL);
        _exit(95);
    }
    if (child < 0) {
        CHECK(child > 0);
        CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
        return 0;
    }
    int status = 0, ended = 0;
    for (int wait = 0; wait < 1000 && !ended; ++wait) {
        ended = waitpid(child, &status, WNOHANG) == child;
        if (!ended) {
            const struct timespec pause = {0, 20000000};
            nanosleep(&pause, NULL);
        }
    }
    const int before = failures;
    if (!ended) {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
        printf("FAILED: %s: the child hung\n", test->mode);
        ++failures;
    }
    const char *log = read_log(dir);
    CHECK(log != NULL);
    if (!strcmp(test->mode, "legacy")) {
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 128 + SIGSEGV && !WCOREDUMP(status));
    } else {
        if (!WIFSIGNALED(status) || WTERMSIG(status) != test->signal)
            printf("%s: status %#x, expected the end by signal %d\n", test->mode, status, test->signal);
        CHECK(WIFSIGNALED(status) && WTERMSIG(status) == test->signal);
        CHECK(!WIFEXITED(status));
        if (log) {
            CHECK(count_of(log, "Test: report signal") == test->reports);
            CHECK(strstr(log, "Crash: startup phase: launcher running\n") != NULL);
            CHECK(strstr(log, "Crash: context phase=launcher running, ") != NULL);
            CHECK(strstr(log, "last checkpoint=[thread ") != NULL && strstr(log, "] Launcher: shown\n") != NULL);
            CHECK(strstr(log, "Crash: signal ") != NULL);
            if (!strcmp(test->mode, "segv")) {
                CHECK(strstr(log, "Crash: thread ") != NULL);
                CHECK(strstr(log, "Crash: registers:") != NULL);
                CHECK(strstr(log, "Crash: stack:") != NULL);
            }
        }
    }
    for (const char *const *text = test->expect; log && text && *text; ++text)
        if (!strstr(log, *text)) { printf("FAILED: %s: log lacks \"%s\"\n", test->mode, *text); ++failures; }
    *core_dumped = WIFSIGNALED(status) && WCOREDUMP(status);
    if (failures != before && log) printf("---- %s log ----\n%s\n", test->mode, log);
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    return ended;
}

static void source_contract(void) {
    FILE *file = fopen(ALN_SOURCE_DIR "/src/loader.c", "rb");
    CHECK(file != NULL);
    if (!file) return;
    static char text[1 << 20];
    const size_t used = fread(text, 1, sizeof(text) - 1, file);
    text[used] = 0;
    fclose(file);
    const char *start = strstr(text, "static void fault(int sig, siginfo_t *info, void *context) {");
    const char *end = start ? strstr(start, "\n}\n") : NULL;
    CHECK(start && end);
    if (!start || !end) return;
    const size_t length = (size_t)(end - start);
    char body[16384];
    CHECK(length < sizeof(body));
    if (length >= sizeof(body)) return;
    memcpy(body, start, length);
    body[length] = 0;
    /* The loader's handler is the one these children model: it claims the report, drains without stdio and ends by
     * the signal. */
    CHECK(strstr(body, "if (!aln_fault_begin()) {") != NULL);
    CHECK(strstr(body, "runtime_log_drain();\n        aln_fault_end(sig);") != NULL);
    CHECK(strstr(body, "aln_fault_write_context(2);") != NULL);
    CHECK(strstr(body, "aln_fault_write_header(2, sig, info);") != NULL);
    CHECK(strstr(body, "aln_fault_write_registers(2, uc);") != NULL);
    CHECK(strstr(body, "aln_fault_write_stack(2, uc);") != NULL);
    CHECK(strstr(body, "aln_fault_arm_deadline(sig, 5, runtime_log_drain_brief);") != NULL);
    CHECK(strstr(body, "runtime_log_drain();\n    aln_fault_end(sig);") != NULL);
    CHECK(!strstr(body, "_exit(") && !strstr(body, "runtime_log_flush()"));
    CHECK(count_of(text, "aln_fault_install(fault);") == 2 && !strstr(text, "sigaction(SIGSEGV"));
}

int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "--child")) return run_child(argv[2], argv[3], strtol(argv[4], NULL, 10));
    source_contract();

    static const char *const nested_text[] = {"Test: fault inside the report\n", NULL};
    static const char *const deadline_text[] = {"Crash: the rest of the report timed out; ending by the original signal\n", NULL};
    static const char *const recover_text[] = {"Test: recovered\n", "Test: continued after the recovered fault\n", NULL};
    static const Case cases[] = {
        {"segv", SIGSEGV, 1, NULL},
        {"bus", SIGBUS, 1, NULL},
        {"ill", SIGILL, 1, NULL},
        {"fpe", SIGFPE, 1, NULL},
        {"raised", SIGSEGV, 1, NULL},
        {"nested", SIGFPE, 1, nested_text},
        {"nested_same", SIGSEGV, 1, NULL},
        {"recover", SIGSEGV, 1, recover_text},
        {"concurrent", SIGSEGV, 1, NULL},
        {"deadline", SIGSEGV, 1, deadline_text},
    };
    /* RLIMIT_CORE 1 writes no core anywhere: a core_pattern pipe ignores 0, not 1. */
    const long no_core = 1, small_core = 64L * 1024 * 1024;
    int core_dumped = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) run_case(argv[0], &cases[i], no_core, &core_dumped);
    static const char *const legacy_text[] = {"Test: legacy report\n", NULL};
    static const Case legacy = {"legacy", 0, 0, legacy_text};
    run_case(argv[0], &legacy, no_core, &core_dumped);

    /* With core files allowed (bounded, in the child's own folder only), the system writes one again; the exit status
     * the loader used before never allowed it. */
    char pattern[512] = "";
    if (core_files_stay_local(pattern, sizeof(pattern))) {
        static const Case with_core = {"segv_core", SIGSEGV, 1, NULL};
        run_case(argv[0], &with_core, small_core, &core_dumped);
        CHECK(core_dumped);
        run_case(argv[0], &legacy, small_core, &core_dumped);
        CHECK(!core_dumped);
    } else {
        printf("note: core_pattern \"%s\" writes outside the test folder; the core file itself was not checked\n", pattern);
    }
    printf("fault signal tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
