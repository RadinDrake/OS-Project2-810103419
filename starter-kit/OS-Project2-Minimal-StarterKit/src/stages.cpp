#include "stages.hpp"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "algorithms.hpp"
#include "protocol.hpp"

namespace {

constexpr std::size_t kMaxTokenBytes = 1u << 20;

// ---------------------------------------------------------------- Stage 1

// Streaming reader of the input file: splits it into physical lines and
// tokens (ASCII space / tab / CR separate tokens) without loading the file.
class RowReader {
public:
    explicit RowReader(int fd) : fd_(fd) {}

    enum class Result { Row, Eof, Error };

    // Reads the next non-empty line into `values`. Empty lines are skipped but
    // counted so that error messages carry the physical line number.
    Result next_row(std::vector<double>& values) {
        values.clear();
        for (;;) {
            bool any_token = false;
            Result r = read_line(values, any_token);
            if (r == Result::Error) return r;
            if (any_token) return Result::Row;
            if (r == Result::Eof) return Result::Eof;
            values.clear();
        }
    }

    std::size_t line_number() const { return line_; }

private:
    int fd_;
    char buf_[65536];
    std::size_t pos_ = 0;
    std::size_t len_ = 0;
    bool eof_ = false;
    std::size_t line_ = 0;

    bool fill() {
        if (eof_) return false;
        for (;;) {
            ssize_t r = ::read(fd_, buf_, sizeof buf_);
            if (r < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (r == 0) {
                eof_ = true;
                return false;
            }
            pos_ = 0;
            len_ = static_cast<std::size_t>(r);
            return true;
        }
    }

    bool flush_token(std::string& token, std::vector<double>& values,
                     bool& any_token) {
        if (token.empty()) return true;
        any_token = true;
        if (values.size() >= proto::kMaxSamples) {
            std::fprintf(stderr,
                         "stage1: line %zu: more than %llu samples in one row\n",
                         line_, static_cast<unsigned long long>(proto::kMaxSamples));
            return false;
        }
        double v = 0.0;
        const char* why = "invalid token";
        if (!algo::parse_token(token.data(), token.size(), v, &why)) {
            std::fprintf(stderr, "stage1: line %zu: invalid token '%.40s%s': %s\n",
                         line_, token.c_str(), token.size() > 40 ? "..." : "", why);
            return false;
        }
        values.push_back(v);
        token.clear();
        return true;
    }

    Result read_line(std::vector<double>& values, bool& any_token) {
        std::string token;
        ++line_;
        bool saw_byte = false;
        for (;;) {
            if (pos_ == len_ && !fill()) {
                if (!eof_) {
                    std::fprintf(stderr, "stage1: line %zu: read error: %s\n", line_,
                                 std::strerror(errno));
                    return Result::Error;
                }
                if (!flush_token(token, values, any_token)) return Result::Error;
                if (!saw_byte) --line_;  // nothing after the last newline
                return Result::Eof;
            }
            char c = buf_[pos_++];
            saw_byte = true;
            if (c == '\n') {
                if (!flush_token(token, values, any_token)) return Result::Error;
                return Result::Row;
            }
            if (c == ' ' || c == '\t' || c == '\r') {
                if (!flush_token(token, values, any_token)) return Result::Error;
                continue;
            }
            if (token.size() >= kMaxTokenBytes) {
                std::fprintf(stderr, "stage1: line %zu: token is too long\n", line_);
                return Result::Error;
            }
            token.push_back(c);
        }
    }
};

}  // namespace

int run_stage1(int path_read_fd, int to_stage2_fd) {
    proto::Message msg;
    proto::RecvStatus st = proto::recv_message(path_read_fd, msg);
    if (st != proto::RecvStatus::Ok || msg.type != proto::MsgType::Path) {
        std::fprintf(stderr, "stage1: could not receive input path: %s\n",
                     proto::describe(st));
        return 1;
    }
    close(path_read_fd);

    int in = ::open(msg.path.c_str(), O_RDONLY);
    if (in < 0) {
        std::fprintf(stderr, "stage1: cannot open '%s': %s\n", msg.path.c_str(),
                     std::strerror(errno));
        return 1;
    }

    RowReader reader(in);
    std::vector<double> values;
    std::vector<double> sorted;
    std::vector<std::uint8_t> mask;
    std::uint64_t rows = 0;

    for (;;) {
        RowReader::Result r = reader.next_row(values);
        if (r == RowReader::Result::Error) {
            close(in);
            return 1;
        }
        if (r == RowReader::Result::Eof) break;

        std::size_t n = values.size();
        sorted = values;
        std::sort(sorted.begin(), sorted.end());
        mask.assign(n, 0);
        algo::detect_outliers_sorted(values.data(), sorted.data(), n, mask.data());

        if (!proto::send_row(to_stage2_fd, rows, values.data(), mask.data(), n)) {
            std::fprintf(stderr, "stage1: cannot send row %llu: %s\n",
                         static_cast<unsigned long long>(rows), std::strerror(errno));
            close(in);
            return 1;
        }
        ++rows;
    }
    close(in);

    if (!proto::send_end(to_stage2_fd, rows)) {
        std::fprintf(stderr, "stage1: cannot send end marker: %s\n",
                     std::strerror(errno));
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- Stage 2

int run_stage2(int from_stage1_fd, int to_stage3_fd) {
    proto::Message msg;
    std::vector<double> normalized;
    std::uint64_t rows = 0;

    for (;;) {
        proto::RecvStatus st = proto::recv_message(from_stage1_fd, msg);
        if (st != proto::RecvStatus::Ok) {
            std::fprintf(stderr, "stage2: receiving from stage1 failed: %s\n",
                         proto::describe(st));
            return 1;
        }
        if (msg.type == proto::MsgType::End) {
            if (msg.a != rows) {
                std::fprintf(stderr, "stage2: row count mismatch (%llu vs %llu)\n",
                             static_cast<unsigned long long>(msg.a),
                             static_cast<unsigned long long>(rows));
                return 1;
            }
            break;
        }
        if (msg.type != proto::MsgType::Row || msg.seq != rows) {
            std::fprintf(stderr, "stage2: unexpected message type/sequence\n");
            return 1;
        }

        normalized.resize(msg.values.size());
        if (!algo::normalize_minmax(msg.values.data(), msg.values.size(),
                                    normalized.data())) {
            std::fprintf(stderr, "stage2: row %llu: numerical error in normalization\n",
                         static_cast<unsigned long long>(rows));
            return 1;
        }
        if (!proto::send_row(to_stage3_fd, rows, normalized.data(), msg.mask.data(),
                             normalized.size())) {
            std::fprintf(stderr, "stage2: cannot send row %llu: %s\n",
                         static_cast<unsigned long long>(rows), std::strerror(errno));
            return 1;
        }
        ++rows;
    }

    if (!proto::send_end(to_stage3_fd, rows)) {
        std::fprintf(stderr, "stage2: cannot send end marker: %s\n",
                     std::strerror(errno));
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- Stage 3

namespace {

bool trace_enabled() {
    static const bool enabled = std::getenv("OS2_TRACE") != nullptr;
    return enabled;
}

struct WorkerHandle {
    pid_t pid = -1;
    int fd = -1;
    std::uint64_t window = 0;
};

bool reap(pid_t pid, int& status) {
    for (;;) {
        pid_t r = ::waitpid(pid, &status, 0);
        if (r == pid) return true;
        if (r < 0 && errno == EINTR) continue;
        return false;
    }
}

// Runs inside the forked worker: repairs exactly one window of the row it
// inherited through fork and writes the answer to its private pipe.
[[noreturn]] void worker_main(const proto::Message& row, std::uint64_t window_id,
                              std::size_t window, int write_fd) {
    std::vector<double> out(window);
    std::size_t start = static_cast<std::size_t>(window_id) * window;
    algo::repair_window(row.values.data() + start, row.mask.data() + start, window,
                        out.data());
    bool sent = proto::send_worker_result(write_fd, row.seq, window_id, out.data(),
                                          window);
    close(write_fd);
    _exit(sent ? 0 : 1);
}

// Validates one worker's reply and stores it at its chunk position.
bool collect_reply(const WorkerHandle& w, const proto::Message& row,
                   std::size_t window, std::vector<double>& result) {
    proto::Message reply;
    proto::RecvStatus st = proto::recv_message(w.fd, reply);
    if (st != proto::RecvStatus::Ok) {
        std::fprintf(stderr, "stage3: window %llu: reply failed: %s\n",
                     static_cast<unsigned long long>(w.window), proto::describe(st));
        return false;
    }
    if (reply.type != proto::MsgType::WorkerResult || reply.seq != row.seq ||
        reply.a != w.window || reply.b != window || reply.values.size() != window) {
        std::fprintf(stderr, "stage3: window %llu: worker sent a wrong reply\n",
                     static_cast<unsigned long long>(w.window));
        return false;
    }
    std::copy(reply.values.begin(), reply.values.end(),
              result.begin() + static_cast<std::ptrdiff_t>(w.window * window));
    proto::Message extra;
    st = proto::recv_message(w.fd, extra);
    if (st != proto::RecvStatus::CleanEof) {
        std::fprintf(stderr, "stage3: window %llu: unexpected extra data from worker\n",
                     static_cast<unsigned long long>(w.window));
        return false;
    }
    return true;
}

// Processes all full windows of one row, at most `limit` workers at a time.
bool process_row(const proto::Message& row, std::size_t window, unsigned limit,
                 int from_stage2_fd, int to_main_fd, std::vector<double>& result) {
    std::size_t windows = row.values.size() / window;
    result.assign(windows * window, 0.0);
    unsigned live = 0;

    for (std::size_t first = 0; first < windows; first += limit) {
        std::size_t batch = std::min<std::size_t>(limit, windows - first);
        std::vector<WorkerHandle> workers;
        workers.reserve(batch);
        bool ok = true;

        for (std::size_t i = 0; i < batch; ++i) {
            std::uint64_t window_id = first + i;
            int fds[2];
            if (::pipe(fds) != 0) {
                std::fprintf(stderr, "stage3: pipe failed: %s\n", std::strerror(errno));
                ok = false;
                break;
            }
            pid_t pid = ::fork();
            if (pid < 0) {
                std::fprintf(stderr, "stage3: fork failed: %s\n", std::strerror(errno));
                close(fds[0]);
                close(fds[1]);
                ok = false;
                break;
            }
            if (pid == 0) {
                close(fds[0]);
                close(from_stage2_fd);
                close(to_main_fd);
                for (const WorkerHandle& other : workers) close(other.fd);
                worker_main(row, window_id, window, fds[1]);
            }
            close(fds[1]);
            workers.push_back({pid, fds[0], window_id});
            ++live;
            if (trace_enabled()) {
                std::fprintf(stderr, "[trace] spawn row=%llu window=%llu pid=%d live=%u\n",
                             static_cast<unsigned long long>(row.seq),
                             static_cast<unsigned long long>(window_id), pid, live);
            }
        }

        // Read every reply to the end before waitpid: a worker that is blocked
        // on a full pipe can only exit once somebody reads its answer.
        for (const WorkerHandle& w : workers) {
            if (!ok || !collect_reply(w, row, window, result)) {
                ok = false;
                proto::drain_fd(w.fd);
            }
            close(w.fd);
        }

        for (const WorkerHandle& w : workers) {
            int status = 0;
            bool reaped = reap(w.pid, status);
            --live;
            if (trace_enabled()) {
                std::fprintf(stderr, "[trace] reap row=%llu window=%llu pid=%d live=%u\n",
                             static_cast<unsigned long long>(row.seq),
                             static_cast<unsigned long long>(w.window), w.pid, live);
            }
            if (!reaped || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                std::fprintf(stderr, "stage3: window %llu: worker failed\n",
                             static_cast<unsigned long long>(w.window));
                ok = false;
            }
        }
        if (!ok) return false;
    }
    return true;
}

}  // namespace

int run_stage3(int from_stage2_fd, int to_main_fd, std::size_t window_size,
               unsigned worker_limit) {
    proto::Message row;
    std::vector<double> result;
    std::uint64_t rows = 0;

    for (;;) {
        proto::RecvStatus st = proto::recv_message(from_stage2_fd, row);
        if (st != proto::RecvStatus::Ok) {
            std::fprintf(stderr, "stage3: receiving from stage2 failed: %s\n",
                         proto::describe(st));
            return 1;
        }
        if (row.type == proto::MsgType::End) {
            if (row.a != rows) {
                std::fprintf(stderr, "stage3: row count mismatch (%llu vs %llu)\n",
                             static_cast<unsigned long long>(row.a),
                             static_cast<unsigned long long>(rows));
                return 1;
            }
            break;
        }
        if (row.type != proto::MsgType::Row || row.seq != rows) {
            std::fprintf(stderr, "stage3: unexpected message type/sequence\n");
            return 1;
        }

        if (!process_row(row, window_size, worker_limit, from_stage2_fd, to_main_fd,
                         result)) {
            return 1;
        }
        std::uint64_t windows = row.values.size() / window_size;
        if (!proto::send_row_result(to_main_fd, rows, windows, window_size,
                                    result.data())) {
            std::fprintf(stderr, "stage3: cannot send row %llu to main: %s\n",
                         static_cast<unsigned long long>(rows), std::strerror(errno));
            return 1;
        }
        ++rows;
    }

    if (!proto::send_end(to_main_fd, rows)) {
        std::fprintf(stderr, "stage3: cannot send end marker: %s\n",
                     std::strerror(errno));
        return 1;
    }
    return 0;
}
