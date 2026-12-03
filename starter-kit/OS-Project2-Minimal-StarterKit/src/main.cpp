#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "protocol.hpp"
#include "stages.hpp"

namespace {

constexpr std::size_t kDefaultWindow = 44100;
constexpr unsigned kDefaultWorkers = 4;
constexpr std::size_t kMaxWindow = 44100;
constexpr unsigned kMaxWorkers = 4;
constexpr const char* kOutputName = "output.txt";

void usage(const char* prog) {
    std::fprintf(stderr,
                 "usage: %s <input-file> [window-size 2..44100 [max-workers 1..4]]\n",
                 prog);
}

// Accepts only plain decimal digits (no sign, no spaces, no suffix).
bool parse_uint(const char* s, unsigned long long lo, unsigned long long hi,
                unsigned long long& out) {
    if (!s || !*s) return false;
    unsigned long long v = 0;
    for (const char* p = s; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + static_cast<unsigned>(*p - '0');
        if (v > hi) return false;
    }
    if (v < lo) return false;
    out = v;
    return true;
}

struct Pipe {
    int r = -1;
    int w = -1;
};

void close_fd(int& fd) {
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

// Forks one stage. The child keeps only the two descriptors it needs, runs
// `body` and leaves through _exit so no parent state is flushed twice.
template <typename Body>
pid_t spawn_stage(Pipe pipes[4], int keep_a, int keep_b, Body body) {
    pid_t pid = ::fork();
    if (pid != 0) return pid;
    for (int i = 0; i < 4; ++i) {
        if (pipes[i].r != keep_a && pipes[i].r != keep_b) close(pipes[i].r);
        if (pipes[i].w != keep_a && pipes[i].w != keep_b) close(pipes[i].w);
    }
    int rc = body();
    _exit(rc);
}

// Writes one ROW record and its CHUNK records for a row result.
bool append_row(std::string& out, const proto::Message& m) {
    char num[64];
    out += "ROW " + std::to_string(m.seq) + " " + std::to_string(m.a) + "\n";
    std::size_t window = static_cast<std::size_t>(m.b);
    for (std::uint64_t c = 0; c < m.a; ++c) {
        out += "CHUNK " + std::to_string(c);
        for (std::size_t i = 0; i < window; ++i) {
            int len = std::snprintf(num, sizeof num, " %.6f", m.values[c * window + i]);
            if (len < 0) return false;
            out.append(num, static_cast<std::size_t>(len));
        }
        out += "\n";
    }
    return true;
}

bool write_file(int fd, const std::string& data) {
    return proto::write_all(fd, data.data(), data.size());
}

// Reads Stage 3 results until the End marker and writes them to `tmp_fd`.
bool collect_results(int from_stage3, int tmp_fd) {
    proto::Message m;
    std::uint64_t rows = 0;
    std::string chunk;
    for (;;) {
        proto::RecvStatus st = proto::recv_message(from_stage3, m);
        if (st != proto::RecvStatus::Ok) {
            std::fprintf(stderr, "main: receiving results failed: %s\n",
                         proto::describe(st));
            return false;
        }
        if (m.type == proto::MsgType::End) {
            if (m.a != rows) {
                std::fprintf(stderr, "main: result count mismatch (%llu vs %llu)\n",
                             static_cast<unsigned long long>(m.a),
                             static_cast<unsigned long long>(rows));
                return false;
            }
            return true;
        }
        if (m.type != proto::MsgType::RowResult || m.seq != rows) {
            std::fprintf(stderr, "main: unexpected result message\n");
            return false;
        }
        chunk.clear();
        if (!append_row(chunk, m) || !write_file(tmp_fd, chunk)) {
            std::fprintf(stderr, "main: cannot write temporary output: %s\n",
                         std::strerror(errno));
            return false;
        }
        ++rows;
    }
}

bool reap_stage(pid_t pid, const char* name) {
    int status = 0;
    for (;;) {
        pid_t r = ::waitpid(pid, &status, 0);
        if (r == pid) break;
        if (r < 0 && errno == EINTR) continue;
        std::fprintf(stderr, "main: waitpid(%s) failed: %s\n", name, std::strerror(errno));
        return false;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    if (WIFEXITED(status)) {
        std::fprintf(stderr, "main: %s exited with status %d\n", name, WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        std::fprintf(stderr, "main: %s was killed by signal %d\n", name, WTERMSIG(status));
    }
    return false;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 2 || argc > 4) {
        usage(argv[0]);
        return 2;
    }
    std::string input_path = argv[1];
    unsigned long long window = kDefaultWindow;
    unsigned long long workers = kDefaultWorkers;
    if (input_path.empty() || input_path.size() > proto::kMaxPathBytes) {
        std::fprintf(stderr, "main: invalid input path\n");
        return 2;
    }
    if (argc >= 3 && !parse_uint(argv[2], 2, kMaxWindow, window)) {
        std::fprintf(stderr, "main: window size must be an integer in [2, %zu]\n",
                     kMaxWindow);
        return 2;
    }
    if (argc == 4 && !parse_uint(argv[3], 1, kMaxWorkers, workers)) {
        std::fprintf(stderr, "main: worker limit must be an integer in [1, %u]\n",
                     kMaxWorkers);
        return 2;
    }

    // A dead reader must surface as EPIPE, not kill the process silently.
    ::signal(SIGPIPE, SIG_IGN);

    std::string tmp_name = std::string(kOutputName) + ".tmp." + std::to_string(getpid());
    int tmp_fd = ::open(tmp_name.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (tmp_fd < 0) {
        std::fprintf(stderr, "main: cannot create temporary file '%s': %s\n",
                     tmp_name.c_str(), std::strerror(errno));
        return 1;
    }

    // path: main->S1, s1s2: S1->S2, s2s3: S2->S3, s3main: S3->main
    Pipe pipes[4];
    for (int i = 0; i < 4; ++i) {
        int fds[2];
        if (::pipe(fds) != 0) {
            std::fprintf(stderr, "main: pipe failed: %s\n", std::strerror(errno));
            for (int j = 0; j < i; ++j) {
                close_fd(pipes[j].r);
                close_fd(pipes[j].w);
            }
            close(tmp_fd);
            unlink(tmp_name.c_str());
            return 1;
        }
        pipes[i].r = fds[0];
        pipes[i].w = fds[1];
    }
    Pipe& path_pipe = pipes[0];
    Pipe& s1s2 = pipes[1];
    Pipe& s2s3 = pipes[2];
    Pipe& s3main = pipes[3];

    pid_t pid1 = spawn_stage(pipes, path_pipe.r, s1s2.w,
                             [&] { return run_stage1(path_pipe.r, s1s2.w); });
    pid_t pid2 = pid1 < 0 ? -1
                          : spawn_stage(pipes, s1s2.r, s2s3.w,
                                        [&] { return run_stage2(s1s2.r, s2s3.w); });
    pid_t pid3 = (pid1 < 0 || pid2 < 0)
                     ? -1
                     : spawn_stage(pipes, s2s3.r, s3main.w, [&] {
                           return run_stage3(s2s3.r, s3main.w,
                                             static_cast<std::size_t>(window),
                                             static_cast<unsigned>(workers));
                       });
    bool ok = pid1 > 0 && pid2 > 0 && pid3 > 0;
    if (!ok) std::fprintf(stderr, "main: fork failed: %s\n", std::strerror(errno));

    // Main only keeps the write end of the path pipe and the read end of the
    // result pipe; every other end belongs to a child.
    close_fd(path_pipe.r);
    close_fd(s1s2.r);
    close_fd(s1s2.w);
    close_fd(s2s3.r);
    close_fd(s2s3.w);
    close_fd(s3main.w);

    if (ok && !proto::send_path(path_pipe.w, input_path)) {
        std::fprintf(stderr, "main: cannot send input path: %s\n", std::strerror(errno));
        ok = false;
    }
    close_fd(path_pipe.w);

    if (ok) ok = collect_results(s3main.r, tmp_fd);
    // Closing the read end lets a failed pipeline unwind through EPIPE/EOF.
    close_fd(s3main.r);

    const std::pair<pid_t, const char*> children[] = {
        {pid1, "stage1"}, {pid2, "stage2"}, {pid3, "stage3"}};
    for (const auto& child : children) {
        if (child.first > 0 && !reap_stage(child.first, child.second)) ok = false;
    }

    if (ok && ::fsync(tmp_fd) != 0 && errno != EINVAL) {
        std::fprintf(stderr, "main: fsync failed: %s\n", std::strerror(errno));
        ok = false;
    }
    if (::close(tmp_fd) != 0) ok = false;

    if (!ok) {
        unlink(tmp_name.c_str());
        std::fprintf(stderr, "main: processing failed; %s was not modified\n", kOutputName);
        return 1;
    }
    if (::rename(tmp_name.c_str(), kOutputName) != 0) {
        std::fprintf(stderr, "main: cannot publish %s: %s\n", kOutputName,
                     std::strerror(errno));
        unlink(tmp_name.c_str());
        return 1;
    }
    return 0;
}
