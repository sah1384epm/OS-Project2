#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

#include "numeric.hpp"
#include "protocol.hpp"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static std::vector<double> iota(int n) {
    std::vector<double> v;
    for (int i = 0; i < n; ++i) v.push_back(i);
    return v;
}
static int count_ones(const std::vector<std::uint8_t>& m) {
    int c = 0;
    for (auto b : m) c += b;
    return c;
}

static void test_tokens() {
    double v; std::string e;
    const char* good[] = {"0", "-0.5", "+1", "1.2e-3", ".5", "5.", "1E5", "-.5e+2", "1e100", "-1e100"};
    for (auto g : good) CHECK(numeric::parse_token(g, v, e));
    const char* bad[] = {"", "abc", "12abc", "x10", "NaN", "Infinity", "inf", "-", ".", "e5", "1e", "1e+",
                         "1.2.3", "0x10", "1,5", "--1", "1e101", "-1e101", "1e400", "1e-400", "1e999999999999"};
    for (auto b : bad) CHECK(!numeric::parse_token(b, v, e));
    CHECK(numeric::parse_token("1.2e-3", v, e) && std::fabs(v - 0.0012) < 1e-15);
}

static void test_outliers() {
    CHECK(count_ones(numeric::detect_outliers(iota(1))) == 0);
    CHECK(count_ones(numeric::detect_outliers(iota(49))) == 0);
    CHECK(count_ones(numeric::detect_outliers(iota(50))) == 0);
    auto m = numeric::detect_outliers(iota(100));
    CHECK(count_ones(m) == 2 && m[0] == 1 && m[99] == 1);
    m = numeric::detect_outliers(iota(51));
    CHECK(m.size() == 51);
    std::vector<double> same(100, 3.0);
    CHECK(count_ones(numeric::detect_outliers(same)) == 0);
    auto sh = iota(100);
    sh[0] = 500; sh[99] = -500;
    m = numeric::detect_outliers(sh);
    CHECK(m.size() == 100 && m[0] == 1 && m[99] == 1 && count_ones(m) == 2);
}

static void test_normalize() {
    std::vector<double> y; std::string e;
    CHECK(numeric::normalize_minmax({5, 5, 5}, y, e) && y[0] == 0 && y[2] == 0);
    CHECK(numeric::normalize_minmax({-1, 0, 1}, y, e) && y[0] == 0 && y[1] == 0.5 && y[2] == 1);
    CHECK(numeric::normalize_minmax({-1e100, 1e100}, y, e) && y[0] == 0 && y[1] == 1);
}

static void test_correct() {
    double v[4] = {0.10, 0.90, 0.80, 0.40}, o[4];
    std::uint8_t m[4] = {0, 1, 1, 0};
    numeric::correct_window(v, m, 4, o);
    CHECK(o[0] == 0.10 && o[1] == 0.25 && o[2] == 0.25 && o[3] == 0.40);
    std::uint8_t all[4] = {1, 1, 1, 1};
    numeric::correct_window(v, all, 4, o);
    for (double x : o) CHECK(x == 0.0);
    std::uint8_t left[4] = {0, 0, 1, 1};
    numeric::correct_window(v, left, 4, o);
    CHECK(o[2] == 0.90 && o[3] == 0.90);
    std::uint8_t right[4] = {1, 1, 0, 0};
    numeric::correct_window(v, right, 4, o);
    CHECK(o[0] == 0.80 && o[1] == 0.80);
    std::uint8_t none[4] = {0, 0, 0, 0};
    numeric::correct_window(v, none, 4, o);
    CHECK(std::memcmp(v, o, sizeof v) == 0);
}

static void test_protocol() {
    using namespace proto;
    std::string err;
    int p[2];
    CHECK(pipe(p) == 0);
    ArrayMsg a; a.seq = 7; a.values = {1.5, -2, 3}; a.mask = {0, 1, 0};
    CHECK(send_array(p[1], a, err));
    Message m;
    CHECK(recv_message(p[0], m, err) == IoStatus::Ok);
    ArrayMsg b;
    CHECK(decode_array(m, b, err) && b.seq == 7 && b.values == a.values && b.mask == a.mask);
    a.mask = {0, 2, 0};
    CHECK(send_array(p[1], a, err));
    CHECK(recv_message(p[0], m, err) == IoStatus::Ok && !decode_array(m, b, err));
    std::uint8_t junk[16] = {1, 2, 3};
    CHECK(write_all(p[1], junk, 16));
    CHECK(recv_message(p[0], m, err) == IoStatus::Error);
    std::uint32_t mg = kMagic, ty = 2; std::uint64_t len = kMaxPayload + 1;
    std::uint8_t h[16]; std::memcpy(h, &mg, 4); std::memcpy(h + 4, &ty, 4); std::memcpy(h + 8, &len, 8);
    CHECK(write_all(p[1], h, 16));
    CHECK(recv_message(p[0], m, err) == IoStatus::Error);
    len = 100; std::memcpy(h + 8, &len, 8);
    CHECK(write_all(p[1], h, 16) && write_all(p[1], "abc", 3));
    close(p[1]);
    CHECK(recv_message(p[0], m, err) == IoStatus::Error);
    CHECK(recv_message(p[0], m, err) == IoStatus::Eof);
    close(p[0]);
}

static void test_big_message() {
    using namespace proto;
    int p[2];
    CHECK(pipe(p) == 0);
    ArrayMsg a; a.seq = 1;
    for (int i = 0; i < 100000; ++i) { a.values.push_back(i * 0.5); a.mask.push_back(i % 7 == 0); }
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        std::string e;
        Writer w; w.u64(a.seq); w.u64(a.values.size());
        w.raw(a.values.data(), a.values.size() * 8); w.raw(a.mask.data(), a.mask.size());
        std::uint8_t h[16]; std::uint32_t mg = kMagic, ty = 2; std::uint64_t len = w.buf.size();
        std::memcpy(h, &mg, 4); std::memcpy(h + 4, &ty, 4); std::memcpy(h + 8, &len, 8);
        write_all(p[1], h, 16);
        for (std::size_t off = 0; off < w.buf.size(); off += 1000)
            write_all(p[1], w.buf.data() + off, std::min<std::size_t>(1000, w.buf.size() - off));
        _exit(0);
    }
    close(p[1]);
    Message m; std::string err; ArrayMsg b;
    CHECK(recv_message(p[0], m, err) == IoStatus::Ok);
    CHECK(decode_array(m, b, err) && b.values == a.values && b.mask == a.mask);
    close(p[0]);
    int st; waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main() {
    test_tokens(); test_outliers(); test_normalize(); test_correct();
    test_protocol(); test_big_message();
    if (g_fail) { std::printf("unit tests: %d failure(s)\n", g_fail); return 1; }
    std::printf("unit tests: all passed\n");
    return 0;
}
