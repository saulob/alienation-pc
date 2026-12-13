/* POSIX native faults: the port's handler writes its report, then the signal is delivered again with its default action,
 * so the process ends the way the system expects (status, core dump policy). */
#ifndef ALN_FAULT_SIGNAL_H
#define ALN_FAULT_SIGNAL_H

#include <signal.h>
#include <stdint.h>
#ifndef _WIN32
#include <ucontext.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*AlnFaultHandler)(int sig, siginfo_t *info, void *context);

/* SIGSEGV, SIGBUS, SIGILL and SIGFPE; 0 when one could not be installed. Installing again replaces the same handler. */
int aln_fault_install(AlnFaultHandler handler);

/* 1: this thread writes the report. 0: it faulted again inside its own report and must end at once. A fault on another
 * thread meanwhile waits here until the reporting thread ends the process. Async-signal-safe. */
int aln_fault_begin(void);

/* "Crash: startup phase: ..." and "Crash: context ..." lines. Async-signal-safe. */
void aln_fault_write_context(int fd);

#ifndef _WIN32
/* The loaded guest image, so stack words and return addresses show their guest offset. */
void aln_fault_set_guest(const void *image, uint64_t size);

/* Signal, code and fault address. Async-signal-safe. */
void aln_fault_write_header(int fd, int sig, const siginfo_t *info);

/* The faulting thread's id and Linux name. Async-signal-safe. */
void aln_fault_write_thread(int fd);

/* General-purpose registers of the faulting context. Async-signal-safe. */
void aln_fault_write_registers(int fd, const ucontext_t *context);

/* The first stack words and the rbp frame chain, read with process_vm_readv so a bad frame cannot fault again. */
void aln_fault_write_stack(int fd, const ucontext_t *context);

/* Ends the report by the original signal when it cannot finish (a dladdr or unwinder lock): the core dump is never
 * traded for a hang. `drain` (may be NULL) runs first so the lines already written reach the log. Async-signal-safe. */
void aln_fault_arm_deadline(int sig, unsigned seconds, void (*drain)(void));
#endif

/* Restores the default action of `sig` and delivers it again; never returns. Async-signal-safe. */
__attribute__((noreturn)) void aln_fault_end(int sig);

#ifdef __cplusplus
}
#endif

#endif
