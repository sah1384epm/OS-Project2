#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace proto {

constexpr std::uint32_t kMagic = 0x4F533250u;
constexpr std::size_t kHeaderSize = 16;
constexpr std::uint64_t kMaxPayload = 16u * 1024u * 1024u;
constexpr std::size_t kMaxSamples = 100000;

enum class MsgType : std::uint32_t {
    Path = 1,
    Array = 2,
    WorkerResult = 3,
    RowResult = 4,
    Done = 5,
    Error = 6
};

enum class ErrCode : std::uint32_t {
    Usage = 1,
    BadInput = 2,
    Io = 3,
    Protocol = 4,
    Process = 5,
    Compute = 6
};

struct Message {
    MsgType type = MsgType::Error;
    std::vector<std::uint8_t> payload;
};

enum class IoStatus { Ok, Eof, Error };

bool write_all(int fd, const void* buf, std::size_t len);
IoStatus read_all(int fd, void* buf, std::size_t len, std::size_t* got);

bool send_message(int fd, MsgType type, const std::vector<std::uint8_t>& payload,
                  std::string& err);
IoStatus recv_message(int fd, Message& msg, std::string& err);

class Writer {
public:
    void u32(std::uint32_t v) { raw(&v, sizeof v); }
    void u64(std::uint64_t v) { raw(&v, sizeof v); }
    void raw(const void* p, std::size_t n);
    std::vector<std::uint8_t> buf;
};

class Reader {
public:
    Reader(const std::uint8_t* p, std::size_t n) : p_(p), n_(n) {}
    std::uint32_t u32();
    std::uint64_t u64();
    bool raw(void* out, std::size_t n);
    std::size_t remaining() const { return n_ - pos_; }
    bool ok() const { return ok_; }
private:
    const std::uint8_t* p_;
    std::size_t n_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

struct ArrayMsg {
    std::uint64_t seq = 0;
    std::vector<double> values;
    std::vector<std::uint8_t> mask;
};

struct WorkerMsg {
    std::uint64_t window_id = 0;
    std::vector<double> values;
};

struct RowMsg {
    std::uint64_t seq = 0;
    std::uint64_t window_size = 0;
    std::uint64_t chunk_count = 0;
    std::vector<double> values;
};

bool send_path(int fd, const std::string& path, std::string& err);
bool decode_path(const Message& m, std::string& path, std::string& err);

bool send_array(int fd, const ArrayMsg& a, std::string& err);
bool decode_array(const Message& m, ArrayMsg& a, std::string& err);

bool send_worker_result(int fd, const WorkerMsg& w, std::string& err);
bool decode_worker_result(const Message& m, std::uint64_t expected_count,
                          WorkerMsg& w, std::string& err);

bool send_row_result(int fd, const RowMsg& r, std::string& err);
bool decode_row_result(const Message& m, RowMsg& r, std::string& err);

bool send_done(int fd, std::uint64_t total_rows, std::string& err);
bool decode_done(const Message& m, std::uint64_t& total_rows, std::string& err);

bool send_error(int fd, ErrCode code, const std::string& text, std::string& err);
bool decode_error(const Message& m, ErrCode& code, std::string& text);

}
