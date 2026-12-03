// Unit tests for the pure numeric functions (no processes, no pipes).

#include "algorithms.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

static bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

static std::vector<std::uint8_t> outliers_of(const std::vector<double>& x) {
    std::vector<double> sorted = x;
    std::sort(sorted.begin(), sorted.end());
    std::vector<std::uint8_t> mask(x.size());
    algo::detect_outliers_sorted(x.data(), sorted.data(), x.size(), mask.data());
    return mask;
}

static bool parses(const std::string& s, double expected) {
    double v = 0;
    return algo::parse_token(s.data(), s.size(), v) && v == expected;
}

static bool rejects(const std::string& s) {
    double v = 0;
    return !algo::parse_token(s.data(), s.size(), v);
}

static void test_parse_token() {
    CHECK(parses("-0.5", -0.5));
    CHECK(parses("1.2e-3", 1.2e-3));
    CHECK(parses("+7", 7));
    CHECK(parses("5.", 5));
    CHECK(parses(".5", 0.5));
    CHECK(parses("1E2", 100));
    CHECK(parses("1e100", 1e100));
    CHECK(parses("-1e100", -1e100));
    CHECK(parses("0e999999", 0));
    for (const char* bad : {"12abc", "0x10", "NaN", "nan", "Infinity", "inf", "",
                            "+", "-", ".", "e5", "1e", "1e+", "1..2", "1,5",
                            "--1", "1e101", "-1e101", "1e400", "1e-400", "1_0"}) {
        CHECK(rejects(bad));
    }
}

static void test_outlier_thresholds() {
    for (std::size_t n : {1u, 2u, 49u}) {
        std::vector<double> x(n);
        for (std::size_t i = 0; i < n; ++i) x[i] = static_cast<double>(i);
        for (auto m : outliers_of(x)) CHECK(m == 0);
    }
    std::vector<double> x50(50);
    for (int i = 0; i < 50; ++i) x50[i] = i;
    for (auto m : outliers_of(x50)) CHECK(m == 0);

    std::vector<double> x51(51);
    for (int i = 0; i < 51; ++i) x51[i] = i;
    // n=51: lower_index=1, upper_index=49 -> values 0 and 50 are outliers.
    auto mask51 = outliers_of(x51);
    for (int i = 0; i < 51; ++i) CHECK(mask51[i] == (i == 0 || i == 50 ? 1 : 0));

    std::vector<double> x100(100);
    for (int i = 0; i < 100; ++i) x100[i] = i;
    auto mask = outliers_of(x100);
    for (int i = 0; i < 100; ++i) CHECK(mask[i] == (i == 0 || i == 99 ? 1 : 0));

    std::vector<double> shuffled(100);
    for (int i = 0; i < 100; ++i) shuffled[i] = (i * 37) % 100;
    mask = outliers_of(shuffled);
    for (int i = 0; i < 100; ++i) {
        CHECK(mask[i] == ((shuffled[i] == 0 || shuffled[i] == 99) ? 1 : 0));
    }
}

static void test_normalize() {
    std::vector<double> x = {-5, 0, 5, 10}, y(4);
    CHECK(algo::normalize_minmax(x.data(), 4, y.data()));
    CHECK(near(y[0], 0) && near(y[1], 1.0 / 3) && near(y[2], 2.0 / 3) && near(y[3], 1));

    std::vector<double> same = {3, 3, 3}, ys(3, 9);
    CHECK(algo::normalize_minmax(same.data(), 3, ys.data()));
    for (double v : ys) CHECK(v == 0.0);

    std::vector<double> big = {-1e100, 1e100}, yb(2);
    CHECK(algo::normalize_minmax(big.data(), 2, yb.data()));
    CHECK(yb[0] == 0.0 && yb[1] == 1.0);

    std::vector<double> neg = {-3, -3.5, -4}, yn(3);
    CHECK(algo::normalize_minmax(neg.data(), 3, yn.data()));
    CHECK(near(yn[0], 1) && near(yn[1], 0.5) && near(yn[2], 0));
    for (double v : yn) CHECK(!std::signbit(v));
}

static void test_repair() {
    // Example from the project statement.
    double values[] = {0.10, 0.90, 0.80, 0.40};
    std::uint8_t mask[] = {0, 1, 1, 0};
    double out[4];
    algo::repair_window(values, mask, 4, out);
    CHECK(near(out[0], 0.10) && near(out[1], 0.25) && near(out[2], 0.25) &&
          near(out[3], 0.40));

    // Only a left neighbour / only a right neighbour.
    double v2[] = {0.2, 0.9, 0.7};
    std::uint8_t m2[] = {0, 1, 1};
    double o2[3];
    algo::repair_window(v2, m2, 3, o2);
    CHECK(near(o2[1], 0.2) && near(o2[2], 0.2));
    std::uint8_t m3[] = {1, 1, 0};
    algo::repair_window(v2, m3, 3, o2);
    CHECK(near(o2[0], 0.7) && near(o2[1], 0.7) && near(o2[2], 0.7));

    // No healthy sample at all -> zeros.
    std::uint8_t m4[] = {1, 1, 1};
    algo::repair_window(v2, m4, 3, o2);
    for (double v : o2) CHECK(v == 0.0);

    // Repaired values are never used as neighbours of later outliers.
    double v5[] = {0.0, 1.0, 1.0, 1.0, 0.5};
    std::uint8_t m5[] = {0, 1, 1, 1, 0};
    double o5[5];
    algo::repair_window(v5, m5, 5, o5);
    for (int i = 1; i <= 3; ++i) CHECK(near(o5[i], 0.25));
}

int main() {
    test_parse_token();
    test_outlier_thresholds();
    test_normalize();
    test_repair();
    if (failures == 0) std::puts("unit tests: all passed");
    return failures == 0 ? 0 : 1;
}
