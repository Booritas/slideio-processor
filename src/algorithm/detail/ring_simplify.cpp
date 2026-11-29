// Requirements: UR-SEG-4
#include "ring_simplify.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

bool lessXY(const Point64& a, const Point64& b) {
    return a.x != b.x ? a.x < b.x : a.y < b.y;
}

double squaredDistance(const Point64& a, const Point64& b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    return dx * dx + dy * dy;
}

// The distance from p to the segment ab (to the point a when ab has no length).
double distanceToSegment(const Point64& p, const Point64& a, const Point64& b) {
    const double abx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double aby = static_cast<double>(b.y) - static_cast<double>(a.y);
    const double apx = static_cast<double>(p.x) - static_cast<double>(a.x);
    const double apy = static_cast<double>(p.y) - static_cast<double>(a.y);
    const double lengthSquared = abx * abx + aby * aby;
    if (lengthSquared == 0.0) {
        return std::sqrt(apx * apx + apy * apy);
    }
    const double t = std::clamp((apx * abx + apy * aby) / lengthSquared, 0.0, 1.0);
    const double dx = apx - t * abx;
    const double dy = apy - t * aby;
    return std::sqrt(dx * dx + dy * dy);
}

double twiceArea(const std::vector<Point64>& ring) {
    double sum = 0.0;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Point64& a = ring[i];
        const Point64& b = ring[(i + 1) % ring.size()];
        sum += static_cast<double>(a.x) * static_cast<double>(b.y) -
               static_cast<double>(b.x) * static_cast<double>(a.y);
    }
    return sum;
}

// Marks in keep[] the vertices Douglas-Peucker retains between the fixed
// indices first and last of ring (last may be ring.size(), standing for ring[0]).
void douglasPeucker(const std::vector<Point64>& ring, size_t first, size_t last, double tolerance,
                    std::vector<char>& keep) {
    const size_t n = ring.size();
    std::vector<std::pair<size_t, size_t>> stack;
    stack.emplace_back(first, last);
    while (!stack.empty()) {
        const auto [lo, hi] = stack.back();
        stack.pop_back();
        if (hi <= lo + 1) {
            continue;
        }
        const Point64& a = ring[lo];
        const Point64& b = ring[hi % n];
        double farthest = -1.0;
        size_t farthestIndex = lo;
        for (size_t i = lo + 1; i < hi; ++i) {
            const double d = distanceToSegment(ring[i], a, b);
            if (d > farthest) {
                farthest = d;
                farthestIndex = i;
            }
        }
        if (farthest > tolerance) {
            keep[farthestIndex] = 1;
            stack.emplace_back(lo, farthestIndex);
            stack.emplace_back(farthestIndex, hi);
        }
    }
}

} // namespace

Polygon simplifyPolygon(const Polygon& polygon, double toleranceLevel0Px) {
    if (!std::isfinite(toleranceLevel0Px)) {
        throw InvalidArgumentError("simplifyPolygon: the tolerance must be finite");
    }
    if (toleranceLevel0Px <= 0.0 || polygon.isEmpty()) {
        return polygon;
    }

    // Every ring, rotated to start at its topmost-then-leftmost vertex.
    const int32_t ringCount = polygon.ringCount();
    std::vector<std::vector<Point64>> rings(static_cast<size_t>(ringCount));
    std::vector<Point64> all;
    for (int32_t r = 0; r < ringCount; ++r) {
        std::vector<Point64>& ring = rings[static_cast<size_t>(r)];
        ring.resize(static_cast<size_t>(polygon.ringPointCount(r)));
        polygon.ringPoints(r, ring.data(), static_cast<int64_t>(ring.size()));
        size_t start = 0;
        for (size_t i = 1; i < ring.size(); ++i) {
            if (ring[i].y < ring[start].y || (ring[i].y == ring[start].y && ring[i].x < ring[start].x)) {
                start = i;
            }
        }
        std::rotate(ring.begin(), ring.begin() + static_cast<std::ptrdiff_t>(start), ring.end());
        all.insert(all.end(), ring.begin(), ring.end());
    }

    // The coordinates that occur more than once in the polygon.
    std::sort(all.begin(), all.end(), lessXY);
    std::vector<Point64> repeated;
    for (size_t i = 1; i < all.size(); ++i) {
        if (all[i] == all[i - 1] && (repeated.empty() || !(repeated.back() == all[i]))) {
            repeated.push_back(all[i]);
        }
    }
    all.clear();
    all.shrink_to_fit();

    Polygon result;
    for (int32_t r = 0; r < ringCount; ++r) {
        const std::vector<Point64>& ring = rings[static_cast<size_t>(r)];
        const size_t n = ring.size();
        std::vector<char> keep(n, 0);
        keep[0] = 1;
        size_t fixedCount = 1;
        for (size_t i = 1; i < n; ++i) {
            if (std::binary_search(repeated.begin(), repeated.end(), ring[i], lessXY)) {
                keep[i] = 1;
                ++fixedCount;
            }
        }
        if (fixedCount == 1) {
            double farthest = -1.0;
            size_t farthestIndex = 1;
            for (size_t i = 1; i < n; ++i) {
                const double d = squaredDistance(ring[i], ring[0]);
                if (d > farthest) {
                    farthest = d;
                    farthestIndex = i;
                }
            }
            keep[farthestIndex] = 1;
        }

        // Douglas-Peucker between consecutive fixed vertices, closing at ring[0].
        std::vector<size_t> fixedIndices;
        for (size_t i = 0; i < n; ++i) {
            if (keep[i]) {
                fixedIndices.push_back(i);
            }
        }
        for (size_t k = 0; k < fixedIndices.size(); ++k) {
            const size_t last = k + 1 < fixedIndices.size() ? fixedIndices[k + 1] : n;
            douglasPeucker(ring, fixedIndices[k], last, toleranceLevel0Px, keep);
        }

        std::vector<Point64> kept;
        for (size_t i = 0; i < n; ++i) {
            if (keep[i]) {
                kept.push_back(ring[i]);
            }
        }
        const std::vector<Point64>& out = (kept.size() >= 3 && twiceArea(kept) != 0.0) ? kept : ring;
        result.addRing(out.data(), static_cast<int64_t>(out.size()), polygon.ringIsHole(r));
    }
    return result;
}

} // namespace slideio::processor::detail
