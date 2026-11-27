#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace numeric {

constexpr double kMaxAbs = 1e100;
constexpr double kClampEps = 1e-12;

bool parse_token(const std::string& tok, double& out, std::string& err);

std::vector<std::uint8_t> detect_outliers(const std::vector<double>& x);

bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y,
                      std::string& err);

void correct_window(const double* v, const std::uint8_t* mask, std::size_t w,
                    double* out);

}
