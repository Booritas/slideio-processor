// Requirements: UR-SEG-12
#include "detail/labelled_distance.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace slideio::processor::detail {

namespace {

[[noreturn]] void throwInvalid(const char* operationName, const std::string& problem) {
    throw InvalidArgumentError((std::string(operationName) + ": labelledDistance: " + problem).c_str());
}

[[noreturn]] void throwInternal(const char* operationName, const std::string& problem) {
    throw InternalError((std::string(operationName) + ": labelledDistance: " + problem).c_str());
}

// Pass 2 on row @p y: @p g the capped column distances to each column's nearest
// seed and @p nearestRow that seed's row; writes the row's distances and labels.
// As exactDistance's transformRow, with the ties pinned: the envelope is built
// and walked in ascending columns, and a column replaces an earlier one only
// when strictly nearer, so an equal candidate never displaces the smaller column.
void transformRow(const char* operationName, int32_t maximum, const int64_t* seeds, int64_t seedStride,
                  const uint16_t* g, const int32_t* nearestRow, int64_t width, int64_t* v, float* outDistance,
                  int64_t* outLabel) {
    const int64_t h = maximum;
    const float capValue = static_cast<float>(maximum);
    std::fill(outDistance, outDistance + width, capValue);
    std::fill(outLabel, outLabel + width, int64_t{-1});
    auto f = [g](int64_t p) {
        const int64_t d = g[p];
        return d * d;
    };
    // The columns that can give a distance of at most H, in runs whose
    // neighbours are at most 2 H + 1 apart. No pixel is within H of columns
    // further apart than that, and a pixel within H of a later run is further
    // than H from every column of an earlier one, so each run is an envelope
    // of its own, answering the pixels within H of it.
    int64_t p = 0;
    while (p < width) {
        if (g[p] > h) {
            ++p;
            continue;
        }
        // The envelope of one run; see exactDistance for the bound that keeps
        // every product far inside int64.
        const int64_t first = p;
        int64_t last = p;
        int64_t k = 0;
        v[0] = p;
        for (int64_t q = p + 1; q < width && q - last <= 2 * h + 1; ++q) {
            if (g[q] > h) {
                continue;
            }
            last = q;
            // Drop the top b = v[k] while its breakpoint with its predecessor a
            // is not left of its breakpoint with q. On equality b is least only
            // at the one point where a, b and q tie, and a, the smaller column,
            // takes that point.
            while (k > 0) {
                const int64_t a = v[k - 1];
                const int64_t b = v[k];
                const int64_t alpha = b - a;
                const int64_t gamma = q - b;
                if (alpha > 4 * h + 1) {
                    throwInternal(operationName, "an envelope gap exceeds its bound");
                }
                if ((f(b) - f(a) - alpha * alpha) * gamma < (f(q) - f(b) + gamma * gamma) * alpha) {
                    break;
                }
                --k;
            }
            v[++k] = q;
        }
        // The row's pixels within H of the run, walking the envelope: on from
        // a = v[j] to b = v[j + 1] only while b is strictly nearer x, that is
        // while f(b) - f(a) < (b - a) (2 x - a - b).
        const int64_t from = std::max<int64_t>(first - h, 0);
        const int64_t to = std::min(last + h, width - 1);
        int64_t j = 0;
        for (int64_t x = from; x <= to; ++x) {
            while (j < k) {
                const int64_t a = v[j];
                const int64_t b = v[j + 1];
                if (f(b) - f(a) >= (b - a) * (2 * x - a - b)) {
                    break;
                }
                ++j;
            }
            const int64_t column = v[j];
            const int64_t dx = x - column;
            if (dx > h || dx < -h) {
                continue;
            }
            const int64_t squared = dx * dx + f(column);
            if (squared <= h * h) {
                outDistance[x] = static_cast<float>(std::sqrt(static_cast<double>(squared)));
                outLabel[x] = seeds[static_cast<int64_t>(nearestRow[column]) * seedStride + column];
            }
        }
        p = last + 1;
    }
}

} // namespace

// The exact Euclidean distance transform of exactDistance (Felzenszwalb and
// Huttenlocher, in two integer passes, capped at H), carrying the nearest
// seed pixel through both:
//  1. per column, g = the distance to the column's nearest seed pixel and its
//     row, capped at H + 1; a seed below replaces one above only when strictly
//     nearer, so of two equally near the smaller row is kept;
//  2. per row, the lower envelope of (x - p)^2 + g(p)^2, whose winning column
//     p = v[j] gives the seed pixel (p, nearestRow[p]) and so its label; of
//     equally near columns the smaller is kept.
// The seed pixel chosen is then the nearest, ties to the smaller column, then
// the smaller row: a rule of the seed pixels alone, the same wherever the
// raster was cut.
void labelledDistance(const char* operationName, const int64_t* seeds, int64_t seedStride, int64_t width,
                      int64_t height, int32_t maximum, float* outDistance, int64_t* outLabel) {
    if (operationName == nullptr) {
        throw InvalidArgumentError("labelledDistance: the operation name is null");
    }
    if (seeds == nullptr || outDistance == nullptr || outLabel == nullptr) {
        throwInvalid(operationName, "a buffer is null");
    }
    if (maximum < 1 || maximum > 4096) {
        throwInvalid(operationName, "the maximum must be 1 to 4096");
    }
    if (width < 0 || height < 0 || height > std::numeric_limits<int32_t>::max()) {
        throwInvalid(operationName, "the raster size is out of range");
    }
    if (seedStride < width) {
        throwInvalid(operationName, "the seed stride is shorter than a row");
    }
    if (width == 0 || height == 0) {
        return;
    }
    const auto cap = static_cast<uint16_t>(maximum + 1);
    const size_t columns = static_cast<size_t>(width);
    const size_t count = static_cast<size_t>(height) * columns;
    std::vector<uint16_t> g(count);
    std::vector<int32_t> nearestRow(count);

    // Pass 1 from above: the nearest seed at or above, per column.
    std::vector<uint16_t> running(columns, cap);
    std::vector<int32_t> runningRow(columns, -1);
    for (int64_t y = 0; y < height; ++y) {
        const int64_t* row = seeds + y * seedStride;
        const size_t offset = static_cast<size_t>(y) * columns;
        for (size_t x = 0; x < columns; ++x) {
            if (row[x] != -1) {
                running[x] = 0;
                runningRow[x] = static_cast<int32_t>(y);
            } else if (running[x] < cap) {
                ++running[x];
            }
            g[offset + x] = running[x];
            nearestRow[offset + x] = runningRow[x];
        }
    }

    // Pass 1 from below: the nearest seed at or below replaces it only when
    // strictly nearer.
    std::fill(running.begin(), running.end(), cap);
    std::fill(runningRow.begin(), runningRow.end(), -1);
    for (int64_t y = height - 1; y >= 0; --y) {
        const int64_t* row = seeds + y * seedStride;
        const size_t offset = static_cast<size_t>(y) * columns;
        for (size_t x = 0; x < columns; ++x) {
            if (row[x] != -1) {
                running[x] = 0;
                runningRow[x] = static_cast<int32_t>(y);
            } else if (running[x] < cap) {
                ++running[x];
            }
            if (running[x] < g[offset + x]) {
                g[offset + x] = running[x];
                nearestRow[offset + x] = runningRow[x];
            }
        }
    }

    // Pass 2 on each row.
    std::vector<int64_t> envelope(columns);
    for (int64_t y = 0; y < height; ++y) {
        const size_t offset = static_cast<size_t>(y) * columns;
        transformRow(operationName, maximum, seeds, seedStride, g.data() + offset, nearestRow.data() + offset,
                     width, envelope.data(), outDistance + offset, outLabel + offset);
    }
}

} // namespace slideio::processor::detail
