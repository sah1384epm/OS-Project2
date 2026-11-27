#include "protocol.hpp"

#include <cerrno>
#include <cstring>
#include <unistd.h>

namespace proto {

bool write_all(int fd, const void* buf, std::size_t len) {
    const std::uint8_t* p = static_cast<const std::uint8_t*>(buf);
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

IoStatus read_all(int fd, void* buf, std::size_t len, std::size_t* got) {
    std::uint8_t* p = static_cast<std::uint8_t*>(buf);
    std::size_t total = 0;
    while (total < len) {
        ssize_t r = ::read(fd, p + total, len - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (got) *got = total;
            return IoStatus::Error;
        }
        if (r == 0) {
            if (got) *got = total;
            if (total == 0) return IoStatus::Eof;
            errno = EIO;
            return IoStatus::Error;
        }
        total += static_cast<std::size_t>(r);
    }
    if (got) *got = total;
    return IoStatus::Ok;
}

bool send_message(int fd, MsgType type, const std::vector<std::uint8_t>& payload,
                  std::string& err) {
    std::uint8_t header[kHeaderSize];
    std::uint32_t magic = kMagic;
    std::uint32_t t = static_cast<std::uint32_t>(type);
    std::uint64_t len = payload.size();
    std::memcpy(header, &magic, 4);
    std::memcpy(header + 4, &t, 4);
    std::memcpy(header + 8, &len, 8);
    if (!write_all(fd, header, sizeof header) ||
        (!payload.empty() && !write_all(fd, payload.data(), payload.size()))) {
        err = std::string("write failed: ") + std::strerror(errno);
        return false;
    }
    return true;
}

IoStatus recv_message(int fd, Message& msg, std::string& err) {
    std::uint8_t header[kHeaderSize];
    std::size_t got = 0;
    IoStatus st = read_all(fd, header, sizeof header, &got);
    if (st == IoStatus::Eof) {
        err = "unexpected EOF (no message)";
        return st;
    }
    if (st == IoStatus::Error) {
        err = got > 0 ? "truncated message header (" + std::to_string(got) +
                            " of 16 bytes)"
                      : std::string("read failed: ") + std::strerror(errno);
        return st;
    }
    std::uint32_t magic, type;
    std::uint64_t len;
    std::memcpy(&magic, header, 4);
    std::memcpy(&type, header + 4, 4);
    std::memcpy(&len, header + 8, 8);
    if (magic != kMagic) {
        err = "bad message magic";
        return IoStatus::Error;
    }
    if (type < static_cast<std::uint32_t>(MsgType::Path) ||
        type > static_cast<std::uint32_t>(MsgType::Error)) {
        err = "unknown message type " + std::to_string(type);
        return IoStatus::Error;
    }
    if (len > kMaxPayload) {
        err = "invalid message length " + std::to_string(len);
        return IoStatus::Error;
    }
    msg.type = static_cast<MsgType>(type);
    msg.payload.assign(static_cast<std::size_t>(len), 0);
    if (len > 0) {
        st = read_all(fd, msg.payload.data(), msg.payload.size(), &got);
        if (st != IoStatus::Ok) {
            err = st == IoStatus::Eof
                      ? "truncated message (EOF before payload)"
                      : "truncated message payload (" + std::to_string(got) +
                            " of " + std::to_string(len) + " bytes)";
            return IoStatus::Error;
        }
    }
    return IoStatus::Ok;
}

void Writer::raw(const void* p, std::size_t n) {
    const std::uint8_t* b = static_cast<const std::uint8_t*>(p);
    buf.insert(buf.end(), b, b + n);
}

std::uint32_t Reader::u32() {
    std::uint32_t v = 0;
    raw(&v, sizeof v);
    return v;
}

std::uint64_t Reader::u64() {
    std::uint64_t v = 0;
    raw(&v, sizeof v);
    return v;
}

bool Reader::raw(void* out, std::size_t n) {
    if (!ok_ || n > n_ - pos_) {
        ok_ = false;
        return false;
    }
    if (n > 0) std::memcpy(out, p_ + pos_, n);
    pos_ += n;
    return true;
}

static bool expect_type(const Message& m, MsgType t, const char* name,
                        std::string& err) {
    if (m.type != t) {
        err = std::string("unexpected message type (wanted ") + name + ")";
        return false;
    }
    return true;
}

bool send_path(int fd, const std::string& path, std::string& err) {
    Writer w;
    w.u64(path.size());
    w.raw(path.data(), path.size());
    return send_message(fd, MsgType::Path, w.buf, err);
}

bool decode_path(const Message& m, std::string& path, std::string& err) {
    if (!expect_type(m, MsgType::Path, "PATH", err)) return false;
    Reader r(m.payload.data(), m.payload.size());
    std::uint64_t len = r.u64();
    if (!r.ok() || len != r.remaining()) {
        err = "invalid path length";
        return false;
    }
    path.assign(static_cast<std::size_t>(len), '\0');
    if (len > 0) r.raw(&path[0], static_cast<std::size_t>(len));
    return true;
}

bool send_array(int fd, const ArrayMsg& a, std::string& err) {
    if (a.values.size() != a.mask.size()) {
        err = "array/mask length mismatch";
        return false;
    }
    Writer w;
    w.buf.reserve(16 + a.values.size() * 9);
    w.u64(a.seq);
    w.u64(a.values.size());
    w.raw(a.values.data(), a.values.size() * sizeof(double));
    w.raw(a.mask.data(), a.mask.size());
    return send_message(fd, MsgType::Array, w.buf, err);
}

bool decode_array(const Message& m, ArrayMsg& a, std::string& err) {
    if (!expect_type(m, MsgType::Array, "ARRAY", err)) return false;
    Reader r(m.payload.data(), m.payload.size());
    a.seq = r.u64();
    std::uint64_t n = r.u64();
    if (!r.ok() || n == 0 || n > kMaxSamples ||
        r.remaining() != n * sizeof(double) + n) {
        err = "invalid array message (bad length)";
        return false;
    }
    a.values.resize(static_cast<std::size_t>(n));
    a.mask.resize(static_cast<std::size_t>(n));
    r.raw(a.values.data(), a.values.size() * sizeof(double));
    r.raw(a.mask.data(), a.mask.size());
    for (std::uint8_t b : a.mask) {
        if (b > 1) {
            err = "invalid outlier mask value";
            return false;
        }
    }
    return true;
}

bool send_worker_result(int fd, const WorkerMsg& wm, std::string& err) {
    Writer w;
    w.buf.reserve(16 + wm.values.size() * sizeof(double));
    w.u64(wm.window_id);
    w.u64(wm.values.size());
    w.raw(wm.values.data(), wm.values.size() * sizeof(double));
    return send_message(fd, MsgType::WorkerResult, w.buf, err);
}

bool decode_worker_result(const Message& m, std::uint64_t expected_count,
                          WorkerMsg& w, std::string& err) {
    if (!expect_type(m, MsgType::WorkerResult, "WORKER_RESULT", err)) return false;
    Reader r(m.payload.data(), m.payload.size());
    w.window_id = r.u64();
    std::uint64_t cnt = r.u64();
    if (!r.ok() || cnt != expected_count ||
        r.remaining() != cnt * sizeof(double)) {
        err = "invalid worker response (bad count/length)";
        return false;
    }
    w.values.resize(static_cast<std::size_t>(cnt));
    r.raw(w.values.data(), w.values.size() * sizeof(double));
    return true;
}

bool send_row_result(int fd, const RowMsg& row, std::string& err) {
    if (row.values.size() != row.chunk_count * row.window_size) {
        err = "row result size mismatch";
        return false;
    }
    Writer w;
    w.buf.reserve(24 + row.values.size() * sizeof(double) + row.chunk_count * 8);
    w.u64(row.seq);
    w.u64(row.chunk_count);
    w.u64(row.window_size);
    for (std::uint64_t j = 0; j < row.chunk_count; ++j) {
        w.u64(j);
        w.raw(row.values.data() + j * row.window_size,
              static_cast<std::size_t>(row.window_size) * sizeof(double));
    }
    return send_message(fd, MsgType::RowResult, w.buf, err);
}

bool decode_row_result(const Message& m, RowMsg& row, std::string& err) {
    if (!expect_type(m, MsgType::RowResult, "ROW_RESULT", err)) return false;
    Reader r(m.payload.data(), m.payload.size());
    row.seq = r.u64();
    row.chunk_count = r.u64();
    row.window_size = r.u64();
    if (!r.ok() || row.window_size == 0 || row.window_size > 44100 ||
        row.chunk_count > kMaxSamples) {
        err = "invalid row result header";
        return false;
    }
    std::uint64_t per_chunk = 8 + row.window_size * sizeof(double);
    if (r.remaining() != row.chunk_count * per_chunk) {
        err = "invalid row result length";
        return false;
    }
    row.values.resize(static_cast<std::size_t>(row.chunk_count * row.window_size));
    for (std::uint64_t j = 0; j < row.chunk_count; ++j) {
        if (r.u64() != j) {
            err = "chunk ids out of order";
            return false;
        }
        r.raw(row.values.data() + j * row.window_size,
              static_cast<std::size_t>(row.window_size) * sizeof(double));
    }
    return r.ok();
}

bool send_done(int fd, std::uint64_t total_rows, std::string& err) {
    Writer w;
    w.u64(total_rows);
    return send_message(fd, MsgType::Done, w.buf, err);
}

bool decode_done(const Message& m, std::uint64_t& total_rows, std::string& err) {
    if (!expect_type(m, MsgType::Done, "DONE", err)) return false;
    Reader r(m.payload.data(), m.payload.size());
    total_rows = r.u64();
    if (!r.ok() || r.remaining() != 0) {
        err = "invalid done message";
        return false;
    }
    return true;
}

bool send_error(int fd, ErrCode code, const std::string& text, std::string& err) {
    Writer w;
    w.u32(static_cast<std::uint32_t>(code));
    std::string t = text.substr(0, 1024);
    w.raw(t.data(), t.size());
    return send_message(fd, MsgType::Error, w.buf, err);
}

bool decode_error(const Message& m, ErrCode& code, std::string& text) {
    if (m.type != MsgType::Error) return false;
    Reader r(m.payload.data(), m.payload.size());
    std::uint32_t c = r.u32();
    if (!r.ok()) return false;
    code = static_cast<ErrCode>(c);
    text.assign(r.remaining(), '\0');
    if (!text.empty()) r.raw(&text[0], text.size());
    return true;
}

}
