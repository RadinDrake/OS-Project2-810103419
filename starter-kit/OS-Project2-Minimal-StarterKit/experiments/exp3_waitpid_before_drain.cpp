// Experiment 3: waitpid before reading a large reply can deadlock.
// The child writes 1 MiB, far more than the pipe capacity. If the parent waits
// first the child blocks in write() forever; reading first lets it finish.
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <vector>

static const size_t kBytes = 1 << 20;

static pid_t spawn_writer(int fds[2]) {
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        std::vector<char> data(kBytes, 'x');
        size_t done = 0;
        while (done < data.size()) {
            ssize_t w = write(fds[1], data.data() + done, data.size() - done);
            if (w < 0) _exit(1);
            done += static_cast<size_t>(w);
        }
        _exit(0);
    }
    close(fds[1]);
    return pid;
}

int main() {
    int fds[2];
    pid_t pid = spawn_writer(fds);
    std::printf("pipe capacity: %d bytes, child writes %zu bytes\n",
                fcntl(fds[0], F_GETPIPE_SZ), kBytes);

    int status = 0;
    bool finished = false;
    for (int i = 0; i < 10 && !finished; ++i) {  // wait up to ~1 s without blocking
        finished = waitpid(pid, &status, WNOHANG) == pid;
        if (!finished) usleep(100000);
    }
    std::printf("A) waitpid first : child %s\n",
                finished ? "exited" : "still blocked in write() -> deadlock");
    if (!finished) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    close(fds[0]);

    pid = spawn_writer(fds);
    size_t total = 0;
    char buf[65536];
    ssize_t r;
    while ((r = read(fds[0], buf, sizeof buf)) > 0) total += static_cast<size_t>(r);
    close(fds[0]);
    waitpid(pid, &status, 0);
    bool good = WIFEXITED(status) && WEXITSTATUS(status) == 0 && total == kBytes;
    std::printf("B) read then wait: %zu bytes received, child %s\n", total,
                good ? "exited 0" : "failed");
    bool confirmed = !finished && good;
    std::printf("prediction (waitpid-first deadlocks): %s\n",
                confirmed ? "CONFIRMED" : "WRONG");
    return confirmed ? 0 : 1;
}
