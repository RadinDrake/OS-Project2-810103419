#pragma once

// Pure numeric functions of the processing contract. They do not touch
// pipes or processes, so they can be unit-tested directly.

#include <cstddef>
#include <cstdint>

namespace algo {

constexpr double kMaxAbsValue = 1e100;
constexpr std::size_t kMinSamplesForOutliers = 50;
constexpr double kClampTolerance = 1e-12;

// Parses one token that must match
//   [+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?
// completely, converts it in the "C" locale and rejects overflow/underflow
// (ERANGE) and |value| > 1e100. On failure `why` points to a static message.
bool parse_token(const char* text, std::size_t len, double& out,
                 const char** why = nullptr);

// Percentile-threshold outlier detection (1 = outlier, 0 = healthy).
// `sorted` is an ascending copy of `x`; for n < 50 nothing is an outlier.
void detect_outliers_sorted(const double* x, const double* sorted,
                            std::size_t n, std::uint8_t* mask);

// Min-Max normalization over all samples (outliers included).
// Returns false when a result leaves [0,1] by more than 1e-12 or is not finite.
bool normalize_minmax(const double* x, std::size_t n, double* y);

// Repairs one window of `window` normalized samples using only healthy
// neighbours inside the same window: average of the nearest healthy sample
// on each side, the only available one, or 0 when the window has none.
// Healthy samples are copied unchanged.
void repair_window(const double* y, const std::uint8_t* mask,
                   std::size_t window, double* out);

}  // namespace algo
