/* The loader's SIGPIPE handling (POSIX only): a write to a socket whose peer has closed its end must fail with
 * EPIPE, not kill the process. Local AF_UNIX socketpair, no network. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

/* In a forked child: the peer's end closes, then writes continue until the kernel has seen the close. */
static void write_to_closed_peer(int ignore_sigpipe) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds)) _exit(90);
    if (ignore_sigpipe) {
        struct sigaction ignore_pipe = {0};
        ignore_pipe.sa_handler = SIG_IGN;
        sigemptyset(&ignore_pipe.sa_mask);
        sigaction(SIGPIPE, &ignore_pipe, NULL);
    }
    close(fds[0]);
    char byte = 'x';
    ssize_t sent = -1;
    int saved_errno = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        sent = write(fds[1], &byte, 1);
        saved_errno = errno;
        if (sent < 0 && saved_errno == EPIPE) break;
        usleep(1000);
    }
    close(fds[1]);
    _exit(sent < 0 && saved_errno == EPIPE ? 0 : 91);
}

static void run_child(int ignore_sigpipe, int *exited_normally, int *exit_code, int *killed_by_sigpipe) {
    pid_t child = fork();
    if (child == 0) write_to_closed_peer(ignore_sigpipe);
    int status = 0;
    waitpid(child, &status, 0);
    *exited_normally = WIFEXITED(status);
    *exit_code = *exited_normally ? WEXITSTATUS(status) : -1;
    *killed_by_sigpipe = WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE;
}

/* Without the ignore disposition the write kills the process: the test is not vacuous. */
static void test_default_disposition_is_killed_by_sigpipe(void) {
    int exited_normally = 0, exit_code = 0, killed_by_sigpipe = 0;
    run_child(0, &exited_normally, &exit_code, &killed_by_sigpipe);
    CHECK(killed_by_sigpipe);
    CHECK(!exited_normally);
}

static void test_ignored_sigpipe_survives_the_write(void) {
    int exited_normally = 0, exit_code = 0, killed_by_sigpipe = 0;
    run_child(1, &exited_normally, &exit_code, &killed_by_sigpipe);
    CHECK(!killed_by_sigpipe);
    CHECK(exited_normally && exit_code == 0);
}

static void ignore_like_the_loader(void) {
    struct sigaction ignore_pipe = {0};
    ignore_pipe.sa_handler = SIG_IGN;
    sigemptyset(&ignore_pipe.sa_mask);
    sigaction(SIGPIPE, &ignore_pipe, NULL);
}

/* A loopback TCP connection the peer has closed (the lobby or a router going away): send() fails with EPIPE or
 * ECONNRESET, a later send fails the same way instead of looping, and the process lives on. */
static void tcp_send_to_closed_peer(void) {
    ignore_like_the_loader();
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    if (listener < 0 || bind(listener, (struct sockaddr *)&address, sizeof(address)) || listen(listener, 1) ||
        getsockname(listener, (struct sockaddr *)&address, &length)) _exit(90);
    const int client = socket(AF_INET, SOCK_STREAM, 0);
    if (client < 0 || connect(client, (struct sockaddr *)&address, sizeof(address))) _exit(91);
    const int peer = accept(listener, NULL, NULL);
    if (peer < 0) _exit(92);
    close(peer);
    char chunk[4096];
    memset(chunk, 'x', sizeof(chunk));
    int saved_errno = 0;
    for (int attempt = 0; attempt < 400 && !saved_errno; ++attempt) {
        if (send(client, chunk, sizeof(chunk), 0) < 0) saved_errno = errno;
        else usleep(1000);
    }
    const int again = send(client, chunk, sizeof(chunk), 0) < 0;
    close(client);
    close(listener);
    _exit((saved_errno == EPIPE || saved_errno == ECONNRESET) && again ? 0 : 93);
}

/* Only SIGPIPE changes: other dispositions and the signal mask stay as they were. */
static void other_signals_unchanged(void) {
    static const int others[] = {SIGINT, SIGTERM, SIGHUP, SIGUSR1, SIGUSR2, SIGCHLD, SIGALRM};
    sigset_t mask_before, mask_after;
    sigprocmask(SIG_BLOCK, NULL, &mask_before);
    struct sigaction before[sizeof(others) / sizeof(*others)];
    for (size_t i = 0; i < sizeof(others) / sizeof(*others); ++i) sigaction(others[i], NULL, &before[i]);
    ignore_like_the_loader();
    sigprocmask(SIG_BLOCK, NULL, &mask_after);
    for (size_t i = 0; i < sizeof(others) / sizeof(*others); ++i) {
        struct sigaction after;
        sigaction(others[i], NULL, &after);
        if (after.sa_handler != before[i].sa_handler) _exit(94);
    }
    for (int signal_number = 1; signal_number < 32; ++signal_number)
        if (sigismember(&mask_before, signal_number) != sigismember(&mask_after, signal_number)) _exit(95);
    struct sigaction pipe_action;
    sigaction(SIGPIPE, NULL, &pipe_action);
    _exit(pipe_action.sa_handler == SIG_IGN ? 0 : 96);
}

static int child_status(void (*body)(void)) {
    pid_t child = fork();
    if (child == 0) body();
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}

static void test_tcp_peer_close_fails_the_send(void) { CHECK(child_status(tcp_send_to_closed_peer) == 0); }
static void test_other_signals_unchanged(void) { CHECK(child_status(other_signals_unchanged) == 0); }

/* The loader installs the disposition in its POSIX branch, before the launcher (and its lobby connection) runs. */
static void test_loader_ignores_sigpipe_before_the_launcher(void) {
    FILE *file = fopen(ALN_SOURCE_DIR "/src/loader.c", "rb");
    CHECK(file != NULL);
    if (!file) return;
    char line[512];
    int number = 0, handler = 0, installed = 0, launcher = 0;
    while (fgets(line, sizeof(line), file)) {
        ++number;
        if (strstr(line, "ignore_pipe.sa_handler = SIG_IGN")) handler = number;
        if (strstr(line, "sigaction(SIGPIPE, &ignore_pipe")) installed = number;
        if (!launcher && strstr(line, "aln_launcher_run(")) launcher = number;
    }
    fclose(file);
    CHECK(handler > 0);
    CHECK(installed > 0);
    CHECK(launcher > 0);
    CHECK(installed < launcher);
}

int main(void) {
    test_default_disposition_is_killed_by_sigpipe();
    test_ignored_sigpipe_survives_the_write();
    test_tcp_peer_close_fails_the_send();
    test_other_signals_unchanged();
    test_loader_ignores_sigpipe_before_the_launcher();
    printf("sigpipe tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
