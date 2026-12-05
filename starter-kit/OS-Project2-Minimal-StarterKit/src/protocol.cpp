#include "protocol.hpp"

#include <unistd.h>

#include <cerrno>
#include <cmath>

namespace proto {

const char* describe(RecvStatus status) {
    switch (status) {
        case RecvStatus::Ok: return "ok";
        case RecvStatus::CleanEof: return "unexpected end of stream";
        case RecvStatus::Truncated: return "truncated message (premature EOF)";
        case RecvStatus::IoError: return "read error";
        case RecvStatus::Invalid: return "invalid message";
    }
    return "unknown";
}

bool write_all(int fd, const void* data, std::size_t len) {
    const char* p = static_cast<const char*>(data);
    while (len > 0) {
        ssize_t w = ::write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) {
            errno = EIO;
            return false;
        }
        p += w;
        len -= static_cast<std::size_t>(w);
    }
    return true;
}

RecvStatus read_exact(int fd, void* data, std::size_t len) {
    char* p = static_cast<char*>(data);
    std::size_t got = 0;
    while (got < len) {
        ssize_t r = ::read(fd, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return RecvStatus::IoError;
        }
        if (r == 0) return got == 0 ? RecvStatus::CleanEof : RecvStatus::Truncated;
        got += static_cast<std::size_t>(r);
    }
    return RecvStatus::Ok;
}

void drain_fd(int fd) {
    char buf[65536];
    for (;;) {
        ssize_t r = ::read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
    }
}

namespace {

bool send_header(int fd, MsgType type, std::uint64_t seq, std::uint64_t a,
                 std::uint64_t b, std::uint64_t payload_len) {
    Header h{};
    h.magic = kMagic;
    h.type = static_cast<std::uint32_t>(type);
    h.seq = seq;
    h.a = a;
    h.b = b;
    h.payload_len = payload_len;
    return write_all(fd, &h, sizeof h);
}

// Checks the header fields against the per-type contract and the global
// limits before any payload byte is trusted or any buffer is allocated.
bool header_valid(const Header& h) {
    if (h.magic != kMagic) return false;
    switch (static_cast<MsgType>(h.type)) {
        case MsgType::Path:
            return h.a >= 1 && h.a <= kMaxPathBytes && h.payload_len == h.a;
        case MsgType::Row:
            return h.a >= 1 && h.a <= kMaxSamples && h.payload_len == h.a * 9;
        case MsgType::End:
            return h.payload_len == 0;
        case MsgType::RowResult:
            if (h.b < 1 || h.b > kMaxWindow) return false;
            if (h.a > kMaxSamples) return false;
            return h.a * h.b <= kMaxSamples && h.payload_len == h.a * h.b * 8;
        case MsgType::WorkerResult:
            return h.b >= 1 && h.b <= kMaxWindow && h.payload_len == h.b * 8;
    }
    return false;
}

bool all_finite(const std::vector<double>& v) {
    for (double d : v) {
        if (!std::isfinite(d)) return false;
    }
    return true;
}

}  // namespace

bool send_path(int fd, const std::string& path) {
    return send_header(fd, MsgType::Path, 0, path.size(), 0, path.size()) &&
           write_all(fd, path.data(), path.size());
}

bool send_row(int fd, std::uint64_t seq, const double* values,
              const std::uint8_t* mask, std::size_t n) {
    return send_header(fd, MsgType::Row, seq, n, 0, n * 9) &&
           write_all(fd, values, n * sizeof(double)) && write_all(fd, mask, n);
}

bool send_end(int fd, std::uint64_t rows) {
    return send_header(fd, MsgType::End, 0, rows, 0, 0);
}

bool send_row_result(int fd, std::uint64_t seq, std::uint64_t chunk_count,
                     std::uint64_t window, const double* values) {
    std::uint64_t count = chunk_count * window;
    return send_header(fd, MsgType::RowResult, seq, chunk_count, window,
                       count * 8) &&
           (count == 0 || write_all(fd, values, count * sizeof(double)));
}

bool send_worker_result(int fd, std::uint64_t seq, std::uint64_t window_id,
                        const double* values, std::uint64_t window) {
    return send_header(fd, MsgType::WorkerResult, seq, window_id, window,
                       window * 8) &&
           write_all(fd, values, window * sizeof(double));
}

RecvStatus recv_message(int fd, Message& msg) {
    Header h{};
    RecvStatus st = read_exact(fd, &h, sizeof h);
    if (st == RecvStatus::CleanEof || st == RecvStatus::IoError) return st;
    if (st == RecvStatus::Truncated) return st;
    if (!header_valid(h)) return RecvStatus::Invalid;

    msg.type = static_cast<MsgType>(h.type);
    msg.seq = h.seq;
    msg.a = h.a;
    msg.b = h.b;
    msg.path.clear();
    msg.values.clear();
    msg.mask.clear();

    auto payload_status = [](RecvStatus s) {
        return s == RecvStatus::CleanEof ? RecvStatus::Truncated : s;
    };

    switch (msg.type) {
        case MsgType::Path:
            msg.path.resize(h.a);
            st = payload_status(read_exact(fd, &msg.path[0], h.a));
            return st;
        case MsgType::Row:
            msg.values.resize(h.a);
            msg.mask.resize(h.a);
            st = payload_status(read_exact(fd, msg.values.data(), h.a * 8));
            if (st != RecvStatus::Ok) return st;
            st = payload_status(read_exact(fd, msg.mask.data(), h.a));
            if (st != RecvStatus::Ok) return st;
            if (!all_finite(msg.values)) return RecvStatus::Invalid;
            for (std::uint8_t m : msg.mask) {
                if (m > 1) return RecvStatus::Invalid;
            }
            return RecvStatus::Ok;
        case MsgType::End:
            return RecvStatus::Ok;
        case MsgType::RowResult:
        case MsgType::WorkerResult: {
            std::uint64_t count =
                msg.type == MsgType::RowResult ? h.a * h.b : h.b;
            msg.values.resize(count);
            if (count > 0) {
                st = payload_status(read_exact(fd, msg.values.data(), count * 8));
                if (st != RecvStatus::Ok) return st;
            }
            return all_finite(msg.values) ? RecvStatus::Ok : RecvStatus::Invalid;
        }
    }
    return RecvStatus::Invalid;
}

}  // namespace proto
