#include "stages.hpp"

#include <cerrno>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "numeric.hpp"
#include "protocol.hpp"

using namespace proto;

namespace {

int fail_stage(const char* name, int out_fd, ErrCode code, const std::string& text) {
    std::fprintf(stderr, "%s: error: %s\n", name, text.c_str());
    std::string ignored;
    send_error(out_fd, code, text, ignored);
    return 1;
}

int forward_error(int out_fd, const Message& m) {
    ErrCode code = ErrCode::Process;
    std::string text = "upstream error";
    decode_error(m, code, text);
    std::string ignored;
    send_error(out_fd, code, text, ignored);
    return 1;
}

}

int run_stage1(int path_read_fd, int to_stage2_fd) {
    const char* S = "stage1";
    std::string err;
    Message m;
    IoStatus st = recv_message(path_read_fd, m, err);
    if (st != IoStatus::Ok)
        return fail_stage(S, to_stage2_fd, ErrCode::Protocol, "no path received: " + err);
    std::string path;
    if (!decode_path(m, path, err)) return fail_stage(S, to_stage2_fd, ErrCode::Protocol, err);
    if (path.empty()) return fail_stage(S, to_stage2_fd, ErrCode::Usage, "empty input path");

    int fd;
    do { fd = ::open(path.c_str(), O_RDONLY); } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return fail_stage(S, to_stage2_fd, ErrCode::Io,
                          "cannot open '" + path + "': " + std::strerror(errno));

    std::uint64_t line_no = 1, seq = 0;
    std::string token;
    std::vector<double> nums;
    bool line_nonblank = false;
    int rc = 0;
    const std::size_t kMaxToken = 65536;

    auto lerr = [&](const std::string& msg) {
        rc = fail_stage(S, to_stage2_fd, ErrCode::BadInput,
                        "line " + std::to_string(line_no) + ": " + msg);
        return false;
    };
    auto finish_token = [&]() -> bool {
        if (token.empty()) return true;
        if (nums.size() >= kMaxSamples)
            return lerr("more than 100000 numbers in one row");
        double v;
        std::string e;
        if (!numeric::parse_token(token, v, e))
            return lerr(e + " '" + token.substr(0, 40) + "'");
        nums.push_back(v);
        token.clear();
        return true;
    };
    auto finish_line = [&]() -> bool {
        if (!finish_token()) return false;
        if (line_nonblank && !nums.empty()) {
            ArrayMsg a;
            a.seq = seq++;
            a.mask = numeric::detect_outliers(nums);
            a.values.swap(nums);
            std::string e;
            if (!send_array(to_stage2_fd, a, e)) {
                rc = fail_stage(S, to_stage2_fd, ErrCode::Io, "send to stage2: " + e);
                return false;
            }
        }
        nums.clear();
        line_nonblank = false;
        ++line_no;
        return true;
    };

    std::vector<char> buf(1 << 16);
    bool ok = true;
    bool pending = false;
    while (ok) {
        ssize_t r = ::read(fd, buf.data(), buf.size());
        if (r < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return fail_stage(S, to_stage2_fd, ErrCode::Io,
                              std::string("read error: ") + std::strerror(errno));
        }
        if (r == 0) break;
        for (ssize_t i = 0; i < r && ok; ++i) {
            char c = buf[static_cast<std::size_t>(i)];
            if (c == '\n') { ok = finish_line(); pending = false; }
            else {
                pending = true;
                if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
                    ok = finish_token();
                } else {
                    line_nonblank = true;
                    if (token.size() >= kMaxToken) ok = lerr("token too long");
                    else token.push_back(c);
                }
            }
        }
    }
    ::close(fd);
    if (!ok) return rc;
    if (pending && !finish_line()) return rc;

    if (!send_done(to_stage2_fd, seq, err))
        return fail_stage(S, to_stage2_fd, ErrCode::Io, "send done: " + err);
    return 0;
}

int run_stage2(int from_stage1_fd, int to_stage3_fd) {
    const char* S = "stage2";
    std::uint64_t expected = 0;
    for (;;) {
        Message m;
        std::string err;
        IoStatus st = recv_message(from_stage1_fd, m, err);
        if (st != IoStatus::Ok)
            return fail_stage(S, to_stage3_fd, ErrCode::Protocol,
                              "stream from stage1 ended without DONE: " + err);
        if (m.type == MsgType::Error) return forward_error(to_stage3_fd, m);
        if (m.type == MsgType::Done) {
            std::uint64_t total;
            if (!decode_done(m, total, err) || total != expected)
                return fail_stage(S, to_stage3_fd, ErrCode::Protocol,
                                  "row count mismatch in DONE");
            if (!send_done(to_stage3_fd, total, err))
                return fail_stage(S, to_stage3_fd, ErrCode::Io, "send done: " + err);
            return 0;
        }
        ArrayMsg a;
        if (!decode_array(m, a, err)) return fail_stage(S, to_stage3_fd, ErrCode::Protocol, err);
        if (a.seq != expected)
            return fail_stage(S, to_stage3_fd, ErrCode::Protocol, "sequence gap");
        ++expected;
        std::vector<double> y;
        if (!numeric::normalize_minmax(a.values, y, err))
            return fail_stage(S, to_stage3_fd, ErrCode::Compute, err);
        a.values.swap(y);
        if (!send_array(to_stage3_fd, a, err))
            return fail_stage(S, to_stage3_fd, ErrCode::Io, "send to stage3: " + err);
    }
}

namespace {

struct Worker {
    pid_t pid = -1;
    int rfd = -1;
};

[[noreturn]] void worker_main(const ArrayMsg& a, std::size_t W, std::uint64_t window,
                              int wfd, const std::vector<int>& close_fds) {
    for (int fd : close_fds) ::close(fd);
    WorkerMsg r;
    r.window_id = window;
    r.values.resize(W);
    const std::size_t off = static_cast<std::size_t>(window) * W;
    numeric::correct_window(&a.values[off], &a.mask[off], W, r.values.data());
    std::string err;
    bool ok = send_worker_result(wfd, r, err);
    ::close(wfd);
    _exit(ok ? 0 : 1);
}

bool reap(pid_t pid, std::string& err) {
    int status = 0;
    pid_t r;
    do { r = ::waitpid(pid, &status, 0); } while (r < 0 && errno == EINTR);
    if (r < 0) { err = std::string("waitpid failed: ") + std::strerror(errno); return false; }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        err = "worker " + std::to_string(pid) + " terminated abnormally";
        return false;
    }
    return true;
}

bool process_row(const ArrayMsg& a, std::size_t W, unsigned C,
                 std::vector<double>& out, std::string& err, int extra_close1,
                 int extra_close2) {
    const std::uint64_t K = a.values.size() / W;
    out.assign(static_cast<std::size_t>(K) * W, 0.0);
    bool ok = true;
    for (std::uint64_t base = 0; base < K && ok; base += C) {
        const std::size_t group = static_cast<std::size_t>(std::min<std::uint64_t>(C, K - base));
        std::vector<Worker> ws;
        ws.reserve(group);
        for (std::size_t i = 0; i < group; ++i) {
            int p[2];
            if (::pipe(p) < 0) { err = std::string("pipe failed: ") + std::strerror(errno); ok = false; break; }
            pid_t pid = ::fork();
            if (pid < 0) {
                err = std::string("fork failed: ") + std::strerror(errno);
                ::close(p[0]); ::close(p[1]);
                ok = false;
                break;
            }
            if (pid == 0) {
                std::vector<int> toclose{p[0], extra_close1, extra_close2};
                for (const Worker& w : ws) toclose.push_back(w.rfd);
                worker_main(a, W, base + i, p[1], toclose);
            }
            ::close(p[1]);
            ws.push_back({pid, p[0]});
        }
        if (ok) {
            for (std::size_t i = 0; i < ws.size() && ok; ++i) {
                Message m;
                IoStatus st = recv_message(ws[i].rfd, m, err);
                if (st != IoStatus::Ok) {
                    if (st == IoStatus::Eof) err = "worker closed pipe without a response";
                    ok = false;
                    break;
                }
                WorkerMsg w;
                if (!decode_worker_result(m, W, w, err)) { ok = false; break; }
                if (w.window_id != base + i) { err = "worker returned wrong window id"; ok = false; break; }
                std::copy(w.values.begin(), w.values.end(),
                          out.begin() + static_cast<std::ptrdiff_t>((base + i) * W));
            }
        }
        for (Worker& w : ws) { ::close(w.rfd); w.rfd = -1; }
        for (const Worker& w : ws) {
            std::string e;
            if (!reap(w.pid, e) && ok) { err = e; ok = false; }
            else if (!ok) { std::string ignore; reap(w.pid, ignore); }
        }
    }
    return ok;
}

}

int run_stage3(int from_stage2_fd, int to_main_fd, std::size_t window_size,
               unsigned worker_limit) {
    const char* S = "stage3";
    std::uint64_t expected = 0;
    for (;;) {
        Message m;
        std::string err;
        IoStatus st = recv_message(from_stage2_fd, m, err);
        if (st != IoStatus::Ok)
            return fail_stage(S, to_main_fd, ErrCode::Protocol,
                              "stream from stage2 ended without DONE: " + err);
        if (m.type == MsgType::Error) return forward_error(to_main_fd, m);
        if (m.type == MsgType::Done) {
            std::uint64_t total;
            if (!decode_done(m, total, err) || total != expected)
                return fail_stage(S, to_main_fd, ErrCode::Protocol, "row count mismatch in DONE");
            if (!send_done(to_main_fd, total, err))
                return fail_stage(S, to_main_fd, ErrCode::Io, "send done: " + err);
            return 0;
        }
        ArrayMsg a;
        if (!decode_array(m, a, err)) return fail_stage(S, to_main_fd, ErrCode::Protocol, err);
        if (a.seq != expected)
            return fail_stage(S, to_main_fd, ErrCode::Protocol, "sequence gap");
        ++expected;

        RowMsg row;
        row.seq = a.seq;
        row.window_size = window_size;
        row.chunk_count = a.values.size() / window_size;
        if (!process_row(a, window_size, worker_limit, row.values, err,
                         from_stage2_fd, to_main_fd))
            return fail_stage(S, to_main_fd, ErrCode::Process, err);
        if (!send_row_result(to_main_fd, row, err))
            return fail_stage(S, to_main_fd, ErrCode::Io, "send to main: " + err);
    }
}
