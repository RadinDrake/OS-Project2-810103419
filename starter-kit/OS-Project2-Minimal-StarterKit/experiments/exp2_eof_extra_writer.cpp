// Experiment 2: a pipe reader sees EOF only when EVERY write end is closed.
// Variant A closes all write ends; variant B leaves one duplicate open in the
// parent. The child reader uses alarm(1) so a missing EOF is reported, not a hang.
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>

static int run(bool keep_extra_writer) {
    int fds[2];
    if (pipe(fds) != 0) return 2;
    int extra = keep_extra_writer ? dup(fds[1]) : -1;
    std::fflush(stdout);  // avoid duplicating buffered output in the child

    pid_t pid = fork();
    if (pid == 0) {
        close(fds[1]);
        if (extra >= 0) close(extra);
        alarm(1);
        char buf[16];
        ssize_t total = 0, r;
        while ((r = read(fds[0], buf, sizeof buf)) > 0) total += r;
        std::printf("  reader: got EOF after %zd bytes\n", total);
        std::fflush(stdout);
        _exit(0);
    }
    close(fds[0]);
    if (write(fds[1], "hello", 5) != 5) return 2;
    close(fds[1]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (extra >= 0) close(extra);
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM) {
        std::printf("  reader: no EOF within 1 s (blocked in read)\n");
        return 1;
    }
    return 0;
}

int main() {
    std::printf("A) all write ends closed:\n");
    int a = run(false);
    std::printf("B) one extra write end still open:\n");
    int b = run(true);
    bool confirmed = a == 0 && b == 1;
    std::printf("prediction (EOF only without extra writer): %s\n",
                confirmed ? "CONFIRMED" : "WRONG");
    return confirmed ? 0 : 1;
}
