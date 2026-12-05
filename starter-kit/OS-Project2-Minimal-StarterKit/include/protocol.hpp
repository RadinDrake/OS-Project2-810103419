#pragma once

// Binary IPC protocol shared by main, the three stages and the workers.
//
// Every message is a fixed-size Header followed by `payload_len` bytes.
// Pipes are byte streams, so message boundaries are logical: the reader
// always reads the header first, validates it, then reads exactly the
// announced payload. Host byte order is used (all processes run on the
// same machine and are related through fork).
//
//   type          seq     a                b           payload
//   Path          -       path length      -           path bytes
//   Row           row id  n (samples)      -           n doubles + n mask bytes
//   End           -       rows sent        -           (none)
//   RowResult     row id  chunk_count      W           chunk_count*W doubles
//   WorkerResult  row id  window id        W           W doubles

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace proto {

constexpr std::uint32_t kMagic = 0x3250534Fu;  // "OSP2"
constexpr std::uint64_t kMaxSamples = 100000;
constexpr std::uint64_t kMaxPathBytes = 4096;
constexpr std::uint64_t kMaxWindow = 44100;

enum class MsgType : std::uint32_t {
    Path = 1,
    Row = 2,
    End = 3,
    RowResult = 4,
    WorkerResult = 5,
};

struct Header {
    std::uint32_t magic;
    std::uint32_t type;
    std::uint64_t seq;
    std::uint64_t a;
    std::uint64_t b;
    std::uint64_t payload_len;
};

struct Message {
    MsgType type = MsgType::End;
    std::uint64_t seq = 0;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::string path;                  // Path
    std::vector<double> values;        // Row, RowResult, WorkerResult
    std::vector<std::uint8_t> mask;    // Row
};

enum class RecvStatus {
    Ok,
    CleanEof,   // EOF exactly at a message boundary
    Truncated,  // EOF in the middle of a header or payload
    IoError,    // read() failed (errno is set)
    Invalid,    // header or payload violates the protocol
};

const char* describe(RecvStatus status);

// Low-level helpers: loop over partial reads/writes and retry on EINTR.
// write_all returns false and sets errno on failure (EPIPE included).
bool write_all(int fd, const void* data, std::size_t len);
// read_exact returns Ok, CleanEof (0 bytes read before EOF), Truncated or IoError.
RecvStatus read_exact(int fd, void* data, std::size_t len);
// Reads and discards until EOF; used to drain a pipe after a failure.
void drain_fd(int fd);

bool send_path(int fd, const std::string& path);
bool send_row(int fd, std::uint64_t seq, const double* values,
              const std::uint8_t* mask, std::size_t n);
bool send_end(int fd, std::uint64_t rows);
bool send_row_result(int fd, std::uint64_t seq, std::uint64_t chunk_count,
                     std::uint64_t window, const double* values);
bool send_worker_result(int fd, std::uint64_t seq, std::uint64_t window_id,
                        const double* values, std::uint64_t window);

// Receives exactly one complete, validated message.
RecvStatus recv_message(int fd, Message& msg);

}  // namespace proto
