#include "algorithms.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace algo {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool token_matches_grammar(const char* s, std::size_t len) {
    std::size_t i = 0;
    if (i < len && (s[i] == '+' || s[i] == '-')) ++i;

    std::size_t int_digits = 0;
    while (i < len && is_digit(s[i])) { ++i; ++int_digits; }

    std::size_t frac_digits = 0;
    if (i < len && s[i] == '.') {
        ++i;
        while (i < len && is_digit(s[i])) { ++i; ++frac_digits; }
        if (int_digits == 0 && frac_digits == 0) return false;
    } else if (int_digits == 0) {
        return false;
    }

    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < len && (s[i] == '+' || s[i] == '-')) ++i;
        std::size_t exp_digits = 0;
        while (i < len && is_digit(s[i])) { ++i; ++exp_digits; }
        if (exp_digits == 0) return false;
    }
    return i == len;
}

}  // namespace

bool parse_token(const char* text, std::size_t len, double& out, const char** why) {
    auto fail = [&](const char* msg) {
        if (why) *why = msg;
        return false;
    };
    if (len == 0) return fail("empty token");
    if (!token_matches_grammar(text, len)) return fail("not a valid decimal number");

    std::string copy(text, len);
    errno = 0;
    char* end = nullptr;
    double v = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size()) return fail("not a valid decimal number");
    if (errno == ERANGE) return fail("number overflows or underflows");
    if (!std::isfinite(v)) return fail("number is not finite");
    if (std::fabs(v) > kMaxAbsValue) return fail("magnitude exceeds 1e100");
    out = v;
    return true;
}

void detect_outliers_sorted(const double* x, const double* sorted, std::size_t n,
                            std::uint8_t* mask) {
    if (n < kMinSamplesForOutliers) {
        for (std::size_t i = 0; i < n; ++i) mask[i] = 0;
        return;
    }
    std::size_t lower_index = (n - 1) / 50;
    std::size_t upper_index = (49 * (n - 1) + 49) / 50;
    double lo = sorted[lower_index];
    double hi = sorted[upper_index];
    for (std::size_t i = 0; i < n; ++i) {
        mask[i] = (x[i] < lo || x[i] > hi) ? 1 : 0;
    }
}

bool normalize_minmax(const double* x, std::size_t n, double* y) {
    if (n == 0) return true;
    double a = x[0];
    double b = x[0];
    for (std::size_t i = 1; i < n; ++i) {
        if (x[i] < a) a = x[i];
        if (x[i] > b) b = x[i];
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (a == b) {
            y[i] = 0.0;
            continue;
        }
        double v = (x[i] - a) / (b - a);
        if (!std::isfinite(v)) return false;
        if (v < 0.0) {
            if (v < -kClampTolerance) return false;
            v = 0.0;
        } else if (v > 1.0) {
            if (v > 1.0 + kClampTolerance) return false;
            v = 1.0;
        }
        y[i] = v == 0.0 ? 0.0 : v;  // never emit -0.0
    }
    return true;
}

void repair_window(const double* y, const std::uint8_t* mask, std::size_t window,
                   double* out) {
    std::vector<double> left(window, 0.0);
    std::vector<std::uint8_t> has_left(window, 0);

    bool seen = false;
    double last = 0.0;
    for (std::size_t i = 0; i < window; ++i) {
        left[i] = last;
        has_left[i] = seen ? 1 : 0;
        if (!mask[i]) {
            seen = true;
            last = y[i];
        }
    }

    bool seen_right = false;
    double next = 0.0;
    for (std::size_t i = window; i-- > 0;) {
        if (!mask[i]) {
            out[i] = y[i];
            seen_right = true;
            next = y[i];
            continue;
        }
        if (has_left[i] && seen_right) {
            out[i] = (left[i] + next) / 2.0;
        } else if (has_left[i]) {
            out[i] = left[i];
        } else if (seen_right) {
            out[i] = next;
        } else {
            out[i] = 0.0;
        }
    }
}

}  // namespace algo
