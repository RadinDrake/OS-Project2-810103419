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

int run_stage3(int from_stage2_fd, int to_main_fd, std::size_t window_size,
               unsigned worker_limit) {
    (void)from_stage2_fd;
    (void)to_main_fd;
    (void)window_size;
    (void)worker_limit;
    return 1;
}
