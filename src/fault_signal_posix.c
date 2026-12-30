#define _GNU_SOURCE
#include "fault_signal.h"
#include "interrupted.h"

#include "startup_phase.h"

#include <execinfo.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

static const int fault_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};
static atomic_long reporting_thread;
static const void *guest_image;
static uint64_t guest_size;

static void write_text(int fd, const char *text, size_t size) {
    while (size) {
        const ssize_t written = write(fd, text, size);
        if (written <= 0) return;
        text += written;
        size -= (size_t)written;
    }
}

static void write_string(int fd, const char *text) { write_text(fd, text, strlen(text)); }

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

static size_t format_unsigned(char *out, size_t size, unsigned long value) {
    char digits[24];
    size_t count = 0;
    do digits[count++] = (char)('0' + value % 10); while ((value /= 10) && count < sizeof(digits));
    size_t used = 0;
    while (count && used + 1 < size) out[used++] = digits[--count];
    if (size) out[used] = 0;
    return used;
}

static size_t format_hex(char *out, size_t size, uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    char reversed[24];
    size_t count = 0;
    do reversed[count++] = digits[value & 15]; while ((value >>= 4) && count < sizeof(reversed));
    size_t used = 0;
    if (used + 1 < size) out[used++] = '0';
    if (used + 1 < size) out[used++] = 'x';
    while (count && used + 1 < size) out[used++] = reversed[--count];
    if (size) out[used] = 0;
    return used;
}

static const char *signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "signal";
    }
}

static const char *code_name(int sig, int code) {
    if (sig == SIGSEGV && code == SEGV_MAPERR) return "not mapped";
    if (sig == SIGSEGV && code == SEGV_ACCERR) return "protection";
    if (sig == SIGBUS && code == BUS_ADRALN) return "misaligned";
    if (sig == SIGBUS && code == BUS_ADRERR) return "nonexistent address";
    if (sig == SIGBUS && code == BUS_OBJERR) return "object error";
    return "unknown";
}

static size_t thread_name(long tid, char *out, size_t size) {
    if (!size) return 0;
    out[0] = 0;
    char path[64] = "/proc/self/task/";
    size_t at = strlen(path);
    at += format_unsigned(path + at, sizeof(path) - at, (unsigned long)tid);
    static const char comm[] = "/comm";
    if (at + sizeof(comm) > sizeof(path)) return 0;
    memcpy(path + at, comm, sizeof(comm));
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t got;
    int interrupted = 0;
    do got = read(fd, out, size - 1); while (got < 0 && interrupted_again(&interrupted));
    close(fd);
    size_t used = got > 0 ? (size_t)got : 0;
    while (used && (out[used - 1] == '\n' || out[used - 1] == '\r')) --used;
    for (size_t i = 0; i < used; ++i)
        if ((unsigned char)out[i] < 0x20) out[i] = '?';
    out[used] = 0;
    return used;
}

void aln_fault_set_guest(const void *image, uint64_t size) {
    guest_image = image;
    guest_size = size;
}

static int guest_offset(uintptr_t address, uintptr_t *offset) {
    if (!guest_image || address < (uintptr_t)guest_image) return 0;
    const uintptr_t at = address - (uintptr_t)guest_image;
    if (at >= guest_size) return 0;
    if (offset) *offset = at;
    return 1;
}

void aln_fault_write_header(int fd, int sig, const siginfo_t *info) {
    char line[320];
    size_t at = 0;
    const char head[] = "Crash: signal ";
    memcpy(line, head, sizeof(head) - 1);
    at += sizeof(head) - 1;
    at += format_unsigned(line + at, sizeof(line) - at, (unsigned long)sig);
    const char name[] = " (";
    memcpy(line + at, name, sizeof(name) - 1);
    at += sizeof(name) - 1;
    const char *label = signal_name(sig);
    memcpy(line + at, label, strlen(label));
    at += strlen(label);
    line[at++] = ')';
    if (info) {
        const char code[] = " code ";
        memcpy(line + at, code, sizeof(code) - 1);
        at += sizeof(code) - 1;
        at += format_unsigned(line + at, sizeof(line) - at, (unsigned long)(unsigned)info->si_code);
        const char why[] = ", ";
        memcpy(line + at, why, sizeof(why) - 1);
        at += sizeof(why) - 1;
        const char *reason = code_name(sig, info->si_code);
        memcpy(line + at, reason, strlen(reason));
        at += strlen(reason);
        if (sig == SIGSEGV || sig == SIGBUS) {
            const char address[] = ", address ";
            memcpy(line + at, address, sizeof(address) - 1);
            at += sizeof(address) - 1;
            at += format_hex(line + at, sizeof(line) - at, (uint64_t)(uintptr_t)info->si_addr);
        }
    }
    line[at++] = '\n';
    write_text(fd, line, at);
}

void aln_fault_write_thread(int fd) {
    const long tid = syscall(SYS_gettid);
    char line[160], number[24], name[32];
    format_unsigned(number, sizeof(number), (unsigned long)tid);
    const char head[] = "Crash: thread ";
    size_t at = sizeof(head) - 1;
    memcpy(line, head, at);
    memcpy(line + at, number, strlen(number));
    at += strlen(number);
    const char open[] = " (";
    memcpy(line + at, open, sizeof(open) - 1);
    at += sizeof(open) - 1;
    const char *label = thread_name(tid, name, sizeof(name)) ? name : "unnamed";
    memcpy(line + at, label, strlen(label));
    at += strlen(label);
    line[at++] = ')';
    line[at++] = '\n';
    write_text(fd, line, at);
}

static size_t put_register(char *line, size_t at, size_t size, const char *name, uint64_t value) {
    line[at++] = ' ';
    memcpy(line + at, name, strlen(name));
    at += strlen(name);
    line[at++] = '=';
    at += format_hex(line + at, size - at, value);
    return at;
}

void aln_fault_write_registers(int fd, const ucontext_t *context) {
    const greg_t *r = context->uc_mcontext.gregs;
    char line[512];
    size_t at = 0;
    const char head[] = "Crash: registers:";
    memcpy(line, head, sizeof(head) - 1);
    at += sizeof(head) - 1;
    const struct { const char *name; int reg; } regs[] = {
        {"rax", REG_RAX}, {"rbx", REG_RBX}, {"rcx", REG_RCX}, {"rdx", REG_RDX}, {"rsi", REG_RSI}, {"rdi", REG_RDI},
        {"rbp", REG_RBP}, {"rsp", REG_RSP}, {"r8", REG_R8}, {"r9", REG_R9}, {"r10", REG_R10}, {"r11", REG_R11},
        {"r12", REG_R12}, {"r13", REG_R13}, {"r14", REG_R14}, {"r15", REG_R15},
    };
    for (size_t i = 0; i < sizeof(regs) / sizeof(*regs) && at + 32 < sizeof(line); ++i)
        at = put_register(line, at, sizeof(line), regs[i].name, (uint64_t)r[regs[i].reg]);
    line[at++] = '\n';
    const char ip[] = "Crash: rip=";
    memcpy(line + at, ip, sizeof(ip) - 1);
    at += sizeof(ip) - 1;
    at += format_hex(line + at, sizeof(line) - at, (uint64_t)r[REG_RIP]);
    const char flags[] = " rflags=";
    memcpy(line + at, flags, sizeof(flags) - 1);
    at += sizeof(flags) - 1;
    at += format_hex(line + at, sizeof(line) - at, (uint64_t)r[REG_EFL]);
    line[at++] = '\n';
    write_text(fd, line, at);
}

static int read_word(uintptr_t address, uintptr_t *value) {
    struct iovec local = {value, sizeof(*value)}, remote = {(void *)address, sizeof(*value)};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)sizeof(*value);
}

static size_t put_address(char *line, size_t at, size_t size, uintptr_t address) {
    at += format_hex(line + at, size - at, (uint64_t)address);
    uintptr_t offset = 0;
    if (guest_offset(address, &offset)) {
        const char guest[] = " guest offset ";
        memcpy(line + at, guest, sizeof(guest) - 1);
        at += sizeof(guest) - 1;
        at += format_hex(line + at, size - at, (uint64_t)offset);
    }
    return at;
}

void aln_fault_write_stack(int fd, const ucontext_t *context) {
    const greg_t *r = context->uc_mcontext.gregs;
    const uintptr_t rsp = (uintptr_t)r[REG_RSP];
    uintptr_t rbp = (uintptr_t)r[REG_RBP];
    char line[320];
    size_t at = 0;
    write_text(fd, "Crash: stack:", sizeof("Crash: stack:") - 1);
    for (int i = 0; i < 8; ++i) {
        uintptr_t word = 0;
        if (!read_word(rsp + (uintptr_t)i * sizeof(word), &word)) break;
        const char item[] = "\nCrash:   [rsp+";
        memcpy(line, item, sizeof(item) - 1);
        at = sizeof(item) - 1;
        at += format_hex(line + at, sizeof(line) - at, (uint64_t)i * sizeof(word));
        const char close[] = "] ";
        memcpy(line + at, close, sizeof(close) - 1);
        at += sizeof(close) - 1;
        at = put_address(line, at, sizeof(line), word);
        write_text(fd, line, at);
    }
    write_text(fd, "\n", 1);
    for (int depth = 0; depth < 24 && rbp; ++depth) {
        uintptr_t frame[2];
        if (!read_word(rbp, &frame[0]) || !read_word(rbp + sizeof(uintptr_t), &frame[1]) || frame[0] <= rbp) break;
        const char item[] = "Crash:   return ";
        memcpy(line, item, sizeof(item) - 1);
        at = sizeof(item) - 1;
        at += format_hex(line + at, sizeof(line) - at, (uint64_t)frame[1]);
        const char via[] = " from frame ";
        memcpy(line + at, via, sizeof(via) - 1);
        at += sizeof(via) - 1;
        at = put_address(line, at, sizeof(line), rbp);
        line[at++] = '\n';
        write_text(fd, line, at);
        rbp = frame[0];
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

static volatile sig_atomic_t deadline_signal;
static void (*volatile deadline_drain)(void);

static void deadline(int unused) {
    (void)unused;
    write_string(2, "Crash: the rest of the report timed out; ending by the original signal\n");
    void (*drain)(void) = deadline_drain;
    if (drain) drain();
    aln_fault_end(deadline_signal ? deadline_signal : SIGABRT);
}

void aln_fault_arm_deadline(int sig, unsigned seconds, void (*drain)(void)) {
    deadline_signal = sig;
    deadline_drain = drain;
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = deadline;
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &only, NULL);
    alarm(seconds);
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
    sigprocmask(SIG_UNBLOCK, &only, NULL);
    raise(sig);
    _exit(128 + sig);
}
