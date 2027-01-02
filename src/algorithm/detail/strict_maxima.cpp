// Requirements: UR-SEG-15, UR-SEG-21
#include "detail/strict_maxima.hpp"

#include "detail/sliding_first.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace slideio::processor::detail {

void markStrictMaxima(const std::vector<double>& values, int64_t width, int64_t height, int32_t distance,
                      double floor, std::vector<int32_t>& rowFirst, std::vector<int32_t>& window,
                      const std::function<void(int64_t x, int64_t y)>& onMaximum) {
    // By value, descending, then by row and column: a total order on the
    // pixels that are not NaN, and one that does not depend on the tile, so
    // the first pixel of a window is the first of its rows' first pixels.
    const auto precedes = [&values](int32_t a, int32_t b) {
        const double va = values[static_cast<size_t>(a)];
        const double vb = values[static_cast<size_t>(b)];
        return va > vb || (va == vb && a < b);
    };
    rowFirst.assign(static_cast<size_t>(width * height), -1);
    window.resize(static_cast<size_t>(std::max(width, height)));
    for (int64_t y = 0; y < height; ++y) {
        const int64_t row = y * width;
        slidingFirst(
            width, distance, window, precedes,
            [&](int64_t x) {
                return std::isnan(values[static_cast<size_t>(row + x)]) ? -1 : static_cast<int32_t>(row + x);
            },
            [&](int64_t x, int32_t first) { rowFirst[static_cast<size_t>(row + x)] = first; });
    }
    for (int64_t x = distance; x < width - distance; ++x) {
        slidingFirst(
            height, distance, window, precedes,
            [&](int64_t y) { return rowFirst[static_cast<size_t>(y * width + x)]; },
            [&](int64_t y, int32_t first) {
                const int64_t i = y * width + x;
                if (first == i && values[static_cast<size_t>(i)] > floor) {
                    onMaximum(x, y);
                }
            });
    }
}

} // namespace slideio::processor::detail
