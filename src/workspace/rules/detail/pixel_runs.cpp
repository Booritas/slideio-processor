// Requirements: UR-SPA-4
#include "pixel_runs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace slideio::processor::detail {

namespace {

// An edge of a ring, in the ring's direction, and the rows of the window whose centre line it
// crosses, `last` excluded.
struct Edge {
    Point64 a;
    Point64 b;
    int64_t first;
    int64_t last;
};

// The edges that cross the centre line of a row of `clip`, by their first row. A line y + 0.5
// holds no vertex, so an edge crosses it when one end is at or above y and the other below.
std::vector<Edge> crossingEdges(const Polygon& polygon, const Rect64& clip) {
    std::vector<Edge> edges;
    std::vector<Point64> ring;
    for (int32_t r = 0; r < polygon.ringCount(); ++r) {
        ring.resize(static_cast<size_t>(polygon.ringPointCount(r)));
        polygon.ringPoints(r, ring.data(), static_cast<int64_t>(ring.size()));
        for (size_t i = 0; i < ring.size(); ++i) {
            const Point64 a = ring[i];
            const Point64 b = ring[i + 1 == ring.size() ? 0 : i + 1];
            const int64_t first = std::max(std::min(a.y, b.y), clip.y);
            const int64_t last = std::min(std::max(a.y, b.y), clip.bottom());
            if (first < last) {
                edges.push_back({a, b, first, last});
            }
        }
    }
    std::sort(edges.begin(), edges.end(),
              [](const Edge& l, const Edge& r) { return l.first < r.first; });
    return edges;
}

// True when the edge crosses the centre line of row y to the right of the centre of pixel x. The
// comparison is the one of Polygon::contains(), rounding included; a centre on the edge is not
// to its left.
bool crossesRightOf(const Edge& e, int64_t x, int64_t y) {
    const double ax = static_cast<double>(e.a.x - x);
    const double bx = static_cast<double>(e.b.x - x);
    const double ay = static_cast<double>(e.a.y - y);
    const double by = static_cast<double>(e.b.y - y);
    const double dy = by - ay;
    const double lhs = (0.5 - ax) * dy;
    const double rhs = (0.5 - ay) * (bx - ax);
    return dy > 0 ? lhs < rhs : lhs > rhs;
}

// The first pixel of row y, from x0 to x1, whose centre the edge does not cross to the right of;
// x1 when there is none before it. The crossing computed in doubles is a guess that the exact
// comparison then moves, by a pixel at most unless the coordinates differ by more than a double
// holds.
int64_t firstPixelPast(const Edge& e, int64_t y, int64_t x0, int64_t x1) {
    const double ay = static_cast<double>(e.a.y - y);
    const double by = static_cast<double>(e.b.y - y);
    const double width = static_cast<double>(e.b.x - e.a.x);
    // Relative to a.x, so that large coordinates cost no precision.
    const double offset = std::ceil((0.5 - ay) * width / (by - ay) - 0.5);
    int64_t x = x0;
    if (offset >= static_cast<double>(x1 - e.a.x)) {
        x = x1;
    } else if (offset > static_cast<double>(x0 - e.a.x)) {
        x = std::clamp(e.a.x + static_cast<int64_t>(offset), x0, x1);
    }
    while (x > x0 && !crossesRightOf(e, x - 1, y)) {
        --x;
    }
    while (x < x1 && crossesRightOf(e, x, y)) {
        ++x;
    }
    return x;
}

// Appends a run that starts at or after the start of the row's last one, joined to it when they
// touch or overlap.
void append(std::vector<PixelRun>& row, const PixelRun& run) {
    if (!row.empty() && run.x0 <= row.back().x1) {
        row.back().x1 = std::max(row.back().x1, run.x1);
    } else {
        row.push_back(run);
    }
}

// Calls use(run) for each run of pixels in both rows, from left to right.
template <typename Use>
void forEachCommonRun(const std::vector<PixelRun>& a, const std::vector<PixelRun>& b, Use use) {
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const PixelRun common{std::max(a[i].x0, b[j].x0), std::min(a[i].x1, b[j].x1)};
        if (common.x0 < common.x1) {
            use(common);
        }
        if (a[i].x1 < b[j].x1) {
            ++i;
        } else {
            ++j;
        }
    }
}

int64_t endRow(const RowRuns& runs) { return runs.y0 + static_cast<int64_t>(runs.rows.size()); }

const std::vector<PixelRun>& rowAt(const RowRuns& runs, int64_t y) {
    return runs.rows[static_cast<size_t>(y - runs.y0)];
}

} // namespace

RowRuns membershipRuns(const Polygon& polygon, const Rect64& window) {
    RowRuns out;
    out.y0 = window.y;
    if (window.isEmpty()) {
        return out;
    }
    out.rows.resize(static_cast<size_t>(window.height));
    // Nothing outside the box is inside the polygon, and within it every difference between a
    // pixel and a vertex fits int64_t.
    const Rect64 clip = window.intersected(polygon.boundingBox());
    if (clip.isEmpty()) {
        return out;
    }
    const std::vector<Edge> edges = crossingEdges(polygon, clip);
    size_t next = 0;
    std::vector<const Edge*> active; // the edges that cross the row
    std::vector<int64_t> crossings;
    for (int64_t y = clip.y; y < clip.bottom(); ++y) {
        active.erase(std::remove_if(active.begin(), active.end(),
                                    [y](const Edge* e) { return e->last <= y; }),
                     active.end());
        for (; next < edges.size() && edges[next].first == y; ++next) {
            active.push_back(&edges[next]);
        }
        crossings.clear();
        for (const Edge* e : active) {
            crossings.push_back(firstPixelPast(*e, y, clip.x, clip.right()));
        }
        std::sort(crossings.begin(), crossings.end());
        // Rings are closed, so the crossings of a row are even in number, and a pixel has an odd
        // number of them to its right exactly when it lies between the two of a pair.
        std::vector<PixelRun>& row = out.rows[static_cast<size_t>(y - window.y)];
        for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
            if (crossings[i] < crossings[i + 1]) {
                append(row, {crossings[i], crossings[i + 1]});
            }
        }
    }
    return out;
}

int64_t runsArea(const RowRuns& runs) {
    int64_t area = 0;
    for (const std::vector<PixelRun>& row : runs.rows) {
        for (const PixelRun& run : row) {
            area += run.x1 - run.x0;
        }
    }
    return area;
}

int64_t intersectionArea(const RowRuns& a, const RowRuns& b) {
    int64_t area = 0;
    const int64_t end = std::min(endRow(a), endRow(b));
    for (int64_t y = std::max(a.y0, b.y0); y < end; ++y) {
        forEachCommonRun(rowAt(a, y), rowAt(b, y),
                         [&area](const PixelRun& run) { area += run.x1 - run.x0; });
    }
    return area;
}

void intersectInto(const RowRuns& a, const RowRuns& b, RowRuns& out) {
    out.y0 = a.y0;
    out.rows.resize(a.rows.size());
    for (std::vector<PixelRun>& row : out.rows) {
        row.clear();
    }
    const int64_t end = std::min(endRow(a), endRow(b));
    for (int64_t y = std::max(a.y0, b.y0); y < end; ++y) {
        std::vector<PixelRun>& row = out.rows[static_cast<size_t>(y - out.y0)];
        forEachCommonRun(rowAt(a, y), rowAt(b, y),
                         [&row](const PixelRun& run) { row.push_back(run); });
    }
}

void unionInto(RowRuns& accumulator, const RowRuns& runs) {
    if (runs.rows.empty()) {
        return;
    }
    if (accumulator.rows.empty()) {
        accumulator = runs;
        return;
    }
    if (runs.y0 < accumulator.y0) {
        accumulator.rows.insert(accumulator.rows.begin(),
                                static_cast<size_t>(accumulator.y0 - runs.y0),
                                std::vector<PixelRun>());
        accumulator.y0 = runs.y0;
    }
    if (endRow(runs) > endRow(accumulator)) {
        accumulator.rows.resize(static_cast<size_t>(endRow(runs) - accumulator.y0));
    }
    std::vector<PixelRun> merged;
    for (size_t i = 0; i < runs.rows.size(); ++i) {
        const std::vector<PixelRun>& added = runs.rows[i];
        if (added.empty()) {
            continue;
        }
        std::vector<PixelRun>& row =
            accumulator.rows[static_cast<size_t>(runs.y0 - accumulator.y0) + i];
        merged.clear();
        size_t k = 0;
        for (const PixelRun& run : added) {
            for (; k < row.size() && row[k].x0 <= run.x0; ++k) {
                append(merged, row[k]);
            }
            append(merged, run);
        }
        for (; k < row.size(); ++k) {
            append(merged, row[k]);
        }
        row.swap(merged);
    }
}

} // namespace slideio::processor::detail
