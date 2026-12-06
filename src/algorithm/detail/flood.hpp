// Requirements: UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-SEG-8, UR-ALG-6, UR-ALG-8
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

// A pixel's flooding state, held where its seed goes: no marker has reached
// it, or it waits in the queue. A flooded pixel holds the index of its seed.
inline constexpr int32_t kUnreached = -1;
inline constexpr int32_t kQueued = -2;

// A pixel is foreground when its sample is neither 0 nor NaN.
inline bool foreground(double value) { return value != 0.0 && !std::isnan(value); }

/// Watershed flooding of one halo'd context, shared by the operations that grow
/// regions from seed pixels. detectMaxima() marks the seeds, run() floods the
/// foreground from them. A pixel is foreground when its value is neither 0 nor
/// NaN; the rest never floods and keeps its seed unreached.
// The flood of one halo'd context: width x height pixels, index i = y * width
// + x. Pixels are ordered by value, descending, then by index, ascending: the
// index orders pixels by row, then column, as level coordinates do, so the
// order does not depend on where the context lies.
class Flood {
public:
    Flood(const std::vector<double>& values, std::vector<int32_t>& seeds, int64_t width, int64_t height)
        : values_(values), seeds_(seeds), width_(width), height_(height) {}

    // Whether pixel a comes before pixel b; both foreground.
    bool precedes(int32_t a, int32_t b) const {
        const double va = values_[static_cast<size_t>(a)];
        const double vb = values_[static_cast<size_t>(b)];
        return va > vb || (va == vb && a < b);
    }

    bool isForeground(int64_t i) const { return foreground(values_[static_cast<size_t>(i)]); }

    // Marks as markers the foreground pixels that come before every other
    // foreground pixel within @p distance (Chebyshev), among those whose whole
    // window lies inside the context: a window reaching beyond it might hold a
    // pixel that comes first, so the pixel is not decided here.
    // A pixel below @p floor, when given, is simply not a marker; it still
    // floods and counts as foreground.
    void detectMaxima(int64_t distance, const std::optional<double>& floor) {
        if (width_ <= 2 * distance || height_ <= 2 * distance) {
            return;
        }
        // Along rows, the first pixel of each window; then along columns, the
        // first of those.
        std::vector<int32_t> rowFirst(seeds_.size(), -1);
        std::vector<int32_t> window(static_cast<size_t>(std::max(width_, height_)));
        for (int64_t y = 0; y < height_; ++y) {
            const int64_t row = y * width_;
            slidingFirst(
                width_, distance, window,
                [&](int64_t x) { return isForeground(row + x) ? static_cast<int32_t>(row + x) : -1; },
                [&](int64_t x, int32_t first) { rowFirst[static_cast<size_t>(row + x)] = first; });
        }
        for (int64_t x = distance; x < width_ - distance; ++x) {
            slidingFirst(
                height_, distance, window, [&](int64_t y) { return rowFirst[static_cast<size_t>(y * width_ + x)]; },
                [&](int64_t y, int32_t first) {
                    const int64_t i = y * width_ + x;
                    if (first == i && (!floor || values_[static_cast<size_t>(i)] >= *floor)) {
                        seeds_[static_cast<size_t>(i)] = first;
                    }
                });
        }
    }

    // Floods the foreground from the marked pixels: each pixel, taken in
    // order, joins the seed of its highest-precedence flooded side neighbour
    // (highest value, ties by level coordinates) at the time the pixel is
    // flooded.
    //
    // With @p bound (Drop mode), a flooded neighbour may claim a pixel only if
    // its seed lies within @p bound (Chebyshev) of the pixel, and the pixel
    // joins the highest-precedence such neighbour. A pixel none may claim
    // stays unflooded, propagates nothing, and is taken again when a later
    // neighbour floods.
    // This gives the order of the whole-image model (DropBounded in
    // tests/algorithm/support/flood_model.cpp): the highest-precedence pixel
    // some neighbour may claim floods next. The queue holds every such pixel,
    // plus pixels that turn out to have no claimant. Whether a neighbour may
    // claim a pixel depends only on which of its neighbours are flooded, and a
    // flooded pixel keeps its seed, so a pixel popped with no claimant cannot
    // gain one until a neighbour floods, and that neighbour queues it again
    // (it is returned to kUnreached for that). Popping it changes nothing
    // else. A pixel is queued at most once at a time, so the queue never holds
    // more entries than foreground pixels.
    // Without @p bound (Fail mode) every queued pixel floods, as it always has.
    void run(std::optional<int64_t> bound = std::nullopt) {
        int64_t waiting = 0;
        for (size_t i = 0; i < seeds_.size(); ++i) {
            waiting += seeds_[i] == kUnreached && isForeground(static_cast<int64_t>(i)) ? 1 : 0;
        }
        std::vector<int32_t> storage;
        storage.reserve(static_cast<size_t>(waiting));
        const auto later = [this](int32_t a, int32_t b) { return precedes(b, a); };
        std::priority_queue<int32_t, std::vector<int32_t>, decltype(later)> queue(later, std::move(storage));
        const auto enqueueNeighbours = [&](int64_t i) {
            forNeighbours(i, [&](int64_t n) {
                if (seeds_[static_cast<size_t>(n)] == kUnreached && isForeground(n)) {
                    seeds_[static_cast<size_t>(n)] = kQueued;
                    queue.push(static_cast<int32_t>(n));
                }
            });
        };
        for (size_t i = 0; i < seeds_.size(); ++i) {
            if (seeds_[i] >= 0) {
                enqueueNeighbours(static_cast<int64_t>(i));
            }
        }
        while (!queue.empty()) {
            const int32_t pixel = queue.top();
            queue.pop();
            int32_t first = -1;
            forNeighbours(pixel, [&](int64_t n) {
                const auto neighbour = static_cast<int32_t>(n);
                if (seeds_[static_cast<size_t>(n)] >= 0 && (first < 0 || precedes(neighbour, first)) &&
                    (!bound || chebyshev(pixel, seeds_[static_cast<size_t>(n)]) <= *bound)) {
                    first = neighbour;
                }
            });
            if (first < 0) {
                // Bounded only: no flooded neighbour's seed is near enough.
                seeds_[static_cast<size_t>(pixel)] = kUnreached;
                continue;
            }
            // Unbounded, a queued pixel has a flooded neighbour: the one that queued it.
            seeds_[static_cast<size_t>(pixel)] = seeds_[static_cast<size_t>(first)];
            enqueueNeighbours(pixel);
        }
    }

private:
    int64_t chebyshev(int64_t a, int64_t b) const {
        return std::max(std::abs(a % width_ - b % width_), std::abs(a / width_ - b / width_));
    }

    template <typename Visit>
    void forNeighbours(int64_t i, Visit visit) const {
        const int64_t x = i % width_;
        const int64_t y = i / width_;
        if (y > 0) {
            visit(i - width_);
        }
        if (x > 0) {
            visit(i - 1);
        }
        if (x + 1 < width_) {
            visit(i + 1);
        }
        if (y + 1 < height_) {
            visit(i + width_);
        }
    }

    // For each k in [distance, count - distance), passes to put(k, first) the
    // pixel among item(k - distance) .. item(k + distance) that comes first,
    // or -1 when all are -1. The candidates still able to come first are kept
    // in @p positions in order, so each item is pushed and dropped once.
    template <typename Item, typename Put>
    void slidingFirst(int64_t count, int64_t distance, std::vector<int32_t>& positions, Item item, Put put) const {
        size_t head = 0;
        size_t tail = 0;
        // The window holds positions k, not pixels: their items are read back.
        for (int64_t k = 0; k < count; ++k) {
            const int32_t candidate = item(k);
            if (candidate >= 0) {
                while (tail > head && precedes(candidate, item(positions[tail - 1]))) {
                    --tail;
                }
                positions[tail++] = static_cast<int32_t>(k);
            }
            if (k >= 2 * distance) {
                const int64_t centre = k - distance;
                while (tail > head && positions[head] < centre - distance) {
                    ++head;
                }
                put(centre, tail > head ? item(positions[head]) : -1);
            }
        }
    }

    const std::vector<double>& values_;
    std::vector<int32_t>& seeds_;
    int64_t width_;
    int64_t height_;
};

} // namespace slideio::processor::detail
