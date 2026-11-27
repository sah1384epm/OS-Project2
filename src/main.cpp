#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "protocol.hpp"
#include "stages.hpp"

using namespace proto;

namespace {

enum { P1R, P1W, P2R, P2W, P3R, P3W, P4R, P4W, NFD };
int g_fd[NFD];

void close_fd(int& fd) {
    if (fd >= 0) { ::close(fd); fd = -1; }
}

bool parse_uint(const char* s, unsigned long lo, unsigned long hi, unsigned long& out) {
    if (!s || !*s) return false;
    unsigned long v = 0;
    std::size_t len = 0;
    for (const char* p = s; *p; ++p, ++len) {
        if (*p < '0' || *p > '9' || len >= 12) return false;
        v = v * 10 + static_cast<unsigned long>(*p - '0');
    }
    if (v < lo || v > hi) return false;
    out = v;
    return true;
}

pid_t spawn(int k1, int k2, const std::function<int()>& body) {
    pid_t pid = ::fork();
    if (pid == 0) {
        for (int i = 0; i < NFD; ++i)
            if (i != k1 && i != k2) close_fd(g_fd[i]);
        _exit(body());
    }
    return pid;
}

bool reap_stage(pid_t pid, const char* name) {
    if (pid < 0) return true;
    int status = 0;
    pid_t r;
    do { r = ::waitpid(pid, &status, 0); } while (r < 0 && errno == EINTR);
    if (r < 0) {
        std::fprintf(stderr, "main: waitpid(%s) failed: %s\n", name, std::strerror(errno));
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "main: %s exited abnormally\n", name);
        return false;
    }
    return true;
}

}

int main(int argc, char* argv[]) {
    if (argc < 2 || argc > 4) {
        std::fprintf(stderr, "usage: %s <input-file> [window-size 2..44100] [max-workers 1..4]\n", argv[0]);
        return 2;
    }
    std::string path = argv[1];
    unsigned long W = 44100, C = 4;
    if (path.empty()) { std::fprintf(stderr, "main: empty input path\n"); return 2; }
    if (argc >= 3 && !parse_uint(argv[2], 2, 44100, W)) {
        std::fprintf(stderr, "main: invalid window size (need integer 2..44100)\n");
        return 2;
    }
    if (argc == 4 && !parse_uint(argv[3], 1, 4, C)) {
        std::fprintf(stderr, "main: invalid worker limit (need integer 1..4)\n");
        return 2;
    }

    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPIPE, &sa, nullptr);

    for (int& f : g_fd) f = -1;
    for (int i = 0; i < NFD; i += 2) {
        int p[2];
        if (::pipe(p) < 0) {
            std::fprintf(stderr, "main: pipe failed: %s\n", std::strerror(errno));
            for (int& f : g_fd) close_fd(f);
            return 1;
        }
        g_fd[i] = p[0];
        g_fd[i + 1] = p[1];
    }

    pid_t pids[3] = {-1, -1, -1};
    const char* names[3] = {"stage1", "stage2", "stage3"};
    bool ok = true;
    std::string tmp_path;
    FILE* out = nullptr;

    pids[0] = spawn(P1R, P2W, [] { return run_stage1(g_fd[P1R], g_fd[P2W]); });
    if (pids[0] < 0) ok = false;
    close_fd(g_fd[P1R]); close_fd(g_fd[P2W]);
    if (ok) {
        pids[1] = spawn(P2R, P3W, [] { return run_stage2(g_fd[P2R], g_fd[P3W]); });
        if (pids[1] < 0) ok = false;
    }
    close_fd(g_fd[P2R]); close_fd(g_fd[P3W]);
    if (ok) {
        pids[2] = spawn(P3R, P4W, [W, C] {
            return run_stage3(g_fd[P3R], g_fd[P4W], W, static_cast<unsigned>(C));
        });
        if (pids[2] < 0) ok = false;
    }
    close_fd(g_fd[P3R]); close_fd(g_fd[P4W]);
    if (!ok) std::fprintf(stderr, "main: fork failed: %s\n", std::strerror(errno));

    if (ok) {
        char tmpl[] = "./.output.txt.tmp.XXXXXX";
        int tfd = ::mkstemp(tmpl);
        if (tfd < 0) {
            std::fprintf(stderr, "main: cannot create temp output: %s\n", std::strerror(errno));
            ok = false;
        } else {
            tmp_path = tmpl;
            mode_t um = ::umask(0); ::umask(um);
            ::fchmod(tfd, 0666 & ~um);
            out = ::fdopen(tfd, "w");
            if (!out) { ::close(tfd); ok = false; }
        }
    }

    std::string err;
    if (ok && !send_path(g_fd[P1W], path, err)) {
        std::fprintf(stderr, "main: cannot send path: %s\n", err.c_str());
        ok = false;
    }
    close_fd(g_fd[P1W]);

    std::uint64_t rows = 0;
    bool got_done = false;
    while (ok && !got_done) {
        Message m;
        IoStatus st = recv_message(g_fd[P4R], m, err);
        if (st != IoStatus::Ok) {
            std::fprintf(stderr, "main: result stream ended without a valid DONE: %s\n", err.c_str());
            ok = false;
            break;
        }
        if (m.type == MsgType::Error) {
            ErrCode c; std::string t;
            decode_error(m, c, t);
            std::fprintf(stderr, "main: pipeline reported failure: %s\n", t.c_str());
            ok = false;
        } else if (m.type == MsgType::Done) {
            std::uint64_t total = 0;
            if (!decode_done(m, total, err) || total != rows) {
                std::fprintf(stderr, "main: DONE row count (%llu) != rows received (%llu)\n",
                             static_cast<unsigned long long>(total),
                             static_cast<unsigned long long>(rows));
                ok = false;
            }
            got_done = ok;
        } else {
            RowMsg r;
            if (!decode_row_result(m, r, err) || r.seq != rows || r.window_size != W) {
                std::fprintf(stderr, "main: invalid row result: %s\n", err.c_str());
                ok = false;
                break;
            }
            std::fprintf(out, "ROW %llu %llu\n", static_cast<unsigned long long>(r.seq),
                         static_cast<unsigned long long>(r.chunk_count));
            for (std::uint64_t j = 0; j < r.chunk_count; ++j) {
                std::fprintf(out, "CHUNK %llu", static_cast<unsigned long long>(j));
                for (std::uint64_t k = 0; k < W; ++k)
                    std::fprintf(out, " %.6f", r.values[j * W + k] + 0.0);
                std::fputc('\n', out);
            }
            if (std::ferror(out)) {
                std::fprintf(stderr, "main: write to temp output failed\n");
                ok = false;
            }
            ++rows;
        }
    }
    close_fd(g_fd[P4R]);

    for (int i = 0; i < 3; ++i)
        if (!reap_stage(pids[i], names[i])) ok = false;

    if (out) {
        if (ok && (std::fflush(out) != 0 || ::fsync(::fileno(out)) != 0)) {
            std::fprintf(stderr, "main: cannot flush output: %s\n", std::strerror(errno));
            ok = false;
        }
        if (std::fclose(out) != 0 && ok) {
            std::fprintf(stderr, "main: cannot close output: %s\n", std::strerror(errno));
            ok = false;
        }
    }
    if (ok && ::rename(tmp_path.c_str(), "output.txt") != 0) {
        std::fprintf(stderr, "main: cannot publish output.txt: %s\n", std::strerror(errno));
        ok = false;
    }
    if (!ok) {
        if (!tmp_path.empty()) ::unlink(tmp_path.c_str());
        for (int& f : g_fd) close_fd(f);
        std::fprintf(stderr, "main: run failed; output.txt not written\n");
        return 1;
    }
    return 0;
}
