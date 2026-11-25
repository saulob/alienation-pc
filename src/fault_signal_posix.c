#define _GNU_SOURCE
#include "fault_signal.h"

#include "startup_phase.h"

#include <execinfo.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static const int fault_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};
static atomic_long reporting_thread;

int aln_fault_install(AlnFaultHandler handler) {
    /* The first backtrace() loads the unwinder (dlopen, malloc), which must not happen inside a fault handler. */
    void *frame;
    backtrace(&frame, 1);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    int installed = 1;
    for (size_t i = 0; i < sizeof(fault_signals) / sizeof(*fault_signals); ++i)
        installed &= sigaction(fault_signals[i], &action, NULL) == 0;
    return installed;
}

int aln_fault_begin(void) {
    const long self = syscall(SYS_gettid);
    long expected = 0;
    if (atomic_compare_exchange_strong(&reporting_thread, &expected, self)) return 1;
    if (expected == self) return 0;
    for (;;) pause();
}

static void write_text(int fd, const char *text, size_t size) {
    while (size) {
        const ssize_t written = write(fd, text, size);
        if (written <= 0) return;
        text += written;
        size -= (size_t)written;
    }
}

void aln_fault_write_context(int fd) {
    static const char phase[] = "Crash: startup phase: ", context[] = "Crash: context ";
    const char *current = aln_startup_phase_current();
    write_text(fd, phase, sizeof(phase) - 1);
    write_text(fd, current, strlen(current));
    write_text(fd, "\n", 1);
    char line[600];
    const size_t start = sizeof(context) - 1;
    memcpy(line, context, start);
    const size_t used = aln_crash_context_describe(line + start, sizeof(line) - start - 1);
    line[start + used] = '\n';
    write_text(fd, line, start + used + 1);
}

void aln_fault_end(int sig) {
    struct sigaction standard;
    memset(&standard, 0, sizeof(standard));
    standard.sa_handler = SIG_DFL;
    sigemptyset(&standard.sa_mask);
    sigaction(sig, &standard, NULL);
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, sig);
    pthread_sigmask(SIG_UNBLOCK, &only, NULL);
    raise(sig);
    _exit(128 + sig);
}
