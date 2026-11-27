#include "numeric.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace numeric {

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool parse_token(const std::string& tok, double& out, std::string& err) {
    const std::size_t n = tok.size();
    std::size_t i = 0;
    if (i < n && (tok[i] == '+' || tok[i] == '-')) ++i;
    std::size_t int_digits = 0, frac_digits = 0;
    while (i < n && is_digit(tok[i])) { ++i; ++int_digits; }
    if (i < n && tok[i] == '.') {
        ++i;
        while (i < n && is_digit(tok[i])) { ++i; ++frac_digits; }
    }
    if (int_digits == 0 && frac_digits == 0) {
        err = "invalid numeric token";
        return false;
    }
    if (i < n && (tok[i] == 'e' || tok[i] == 'E')) {
        ++i;
        if (i < n && (tok[i] == '+' || tok[i] == '-')) ++i;
        std::size_t exp_digits = 0;
        while (i < n && is_digit(tok[i])) { ++i; ++exp_digits; }
        if (exp_digits == 0) {
            err = "invalid numeric token";
            return false;
        }
    }
    if (i != n) {
        err = "invalid numeric token";
        return false;
    }
    errno = 0;
    char* end = nullptr;
    double v = std::strtod(tok.c_str(), &end);
    if (end != tok.c_str() + n) {
        err = "invalid numeric token";
        return false;
    }
    if (errno == ERANGE) {
        err = "numeric conversion error (overflow/underflow)";
        return false;
    }
    if (!std::isfinite(v)) {
        err = "non-finite value";
        return false;
    }
    if (std::fabs(v) > kMaxAbs) {
        err = "absolute value exceeds 1e100";
        return false;
    }
    out = v;
    return true;
}

std::vector<std::uint8_t> detect_outliers(const std::vector<double>& x) {
    const std::size_t n = x.size();
    std::vector<std::uint8_t> mask(n, 0);
    if (n < 50) return mask;
    std::vector<double> s(x);
    std::sort(s.begin(), s.end());
    const std::size_t lower = (n - 1) / 50;
    const std::size_t upper = (49 * (n - 1) + 49) / 50;
    const double L = s[lower];
    const double U = s[upper];
    for (std::size_t i = 0; i < n; ++i)
        mask[i] = (x[i] < L || x[i] > U) ? 1 : 0;
    return mask;
}

bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y,
                      std::string& err) {
    y.assign(x.size(), 0.0);
    if (x.empty()) return true;
    double a = x[0], b = x[0];
    for (double v : x) {
        if (v < a) a = v;
        if (v > b) b = v;
    }
    if (a == b) return true;
    const double range = b - a;
    for (std::size_t i = 0; i < x.size(); ++i) {
        double v = (x[i] - a) / range;
        if (!std::isfinite(v)) {
            err = "non-finite normalised value";
            return false;
        }
        if (v < 0.0) {
            if (v < -kClampEps) { err = "normalised value below 0"; return false; }
            v = 0.0;
        } else if (v > 1.0) {
            if (v > 1.0 + kClampEps) { err = "normalised value above 1"; return false; }
            v = 1.0;
        }
        y[i] = v;
    }
    return true;
}

void correct_window(const double* v, const std::uint8_t* mask, std::size_t w,
                    double* out) {
    std::vector<std::ptrdiff_t> left(w), right(w);
    std::ptrdiff_t last = -1;
    for (std::size_t i = 0; i < w; ++i) {
        left[i] = last;
        if (!mask[i]) last = static_cast<std::ptrdiff_t>(i);
    }
    last = -1;
    for (std::size_t i = w; i-- > 0;) {
        right[i] = last;
        if (!mask[i]) last = static_cast<std::ptrdiff_t>(i);
    }
    for (std::size_t i = 0; i < w; ++i) {
        if (!mask[i]) {
            out[i] = v[i];
            continue;
        }
        const std::ptrdiff_t l = left[i], r = right[i];
        if (l >= 0 && r >= 0) out[i] = (v[l] + v[r]) / 2.0;
        else if (l >= 0) out[i] = v[l];
        else if (r >= 0) out[i] = v[r];
        else out[i] = 0.0;
    }
}

}
