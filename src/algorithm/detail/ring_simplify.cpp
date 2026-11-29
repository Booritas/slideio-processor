// Requirements: UR-SEG-4, UR-SEG-10
#include "ring_simplify.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();

bool lessXY(const Point64& a, const Point64& b) {
    return a.x != b.x ? a.x < b.x : a.y < b.y;
}

bool topLeftBefore(const Point64& a, const Point64& b) {
    return a.y != b.y ? a.y < b.y : a.x < b.x;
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

int signOf(double v) {
    return v > 0.0 ? 1 : (v < 0.0 ? -1 : 0);
}

// Exact orientation of c against the line ab. Level-0 coordinates are
// non-negative and below 2^31, so every product and the difference fit int64.
int orientation(const Point64& a, const Point64& b, const Point64& c) {
    const int64_t v = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    return v > 0 ? 1 : (v < 0 ? -1 : 0);
}

int64_t turnAt(const Point64& prev, const Point64& cur, const Point64& next) {
    return (cur.x - prev.x) * (next.y - cur.y) - (cur.y - prev.y) * (next.x - cur.x);
}

// Whether p lies on the closed segment ab.
bool onSegment(const Point64& p, const Point64& a, const Point64& b) {
    return orientation(a, b, p) == 0 && std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) &&
           std::min(a.y, b.y) <= p.y && p.y <= std::max(a.y, b.y);
}

// Whether p lies on segment ab other than at its ends.
bool insideSegment(const Point64& p, const Point64& a, const Point64& b) {
    return !(p == a) && !(p == b) && onSegment(p, a, b);
}

// Whether the collinear segments ab and cd share a stretch of positive length.
bool collinearOverlap(const Point64& a, const Point64& b, const Point64& c, const Point64& d) {
    const bool useX = a.x != b.x || c.x != d.x;
    const int64_t lo1 = useX ? std::min(a.x, b.x) : std::min(a.y, b.y);
    const int64_t hi1 = useX ? std::max(a.x, b.x) : std::max(a.y, b.y);
    const int64_t lo2 = useX ? std::min(c.x, d.x) : std::min(c.y, d.y);
    const int64_t hi2 = useX ? std::max(c.x, d.x) : std::max(c.y, d.y);
    return std::min(hi1, hi2) > std::max(lo1, lo2);
}

struct Direction {
    int64_t x;
    int64_t y;
};

Direction directionOf(const Point64& from, const Point64& to) {
    return {to.x - from.x, to.y - from.y};
}

int64_t crossOf(const Direction& a, const Direction& b) {
    return a.x * b.y - a.y * b.x;
}

bool sameDirection(const Direction& a, const Direction& b) {
    return crossOf(a, b) == 0 && a.x * b.x + a.y * b.y > 0;
}

bool isZero(const Direction& a) {
    return a.x == 0 && a.y == 0;
}

// Whether w lies strictly inside the sweep from u1 to u2 in the direction of
// positive cross products. u1 and u2 are not the same direction, and w is
// neither of them.
bool strictlyBetween(const Direction& u1, const Direction& u2, const Direction& w) {
    const int64_t c = crossOf(u1, u2);
    if (c > 0) {
        return crossOf(u1, w) > 0 && crossOf(w, u2) > 0;
    }
    if (c < 0) {
        return !(crossOf(u2, w) >= 0 && crossOf(w, u1) >= 0);
    }
    return crossOf(u1, w) > 0; // u1 and u2 opposite: a half-turn sweep
}

// Two strands through one point, each given by its two directions away from
// it, conflict when they interleave (cross there) or share a direction (share
// a segment), or when either is degenerate.
bool strandsConflict(const Direction& a1, const Direction& a2, const Direction& b1, const Direction& b2) {
    if (isZero(a1) || isZero(a2) || isZero(b1) || isZero(b2) || sameDirection(a1, a2) || sameDirection(b1, b2)) {
        return true;
    }
    for (const Direction& b : {b1, b2}) {
        if (sameDirection(b, a1) || sameDirection(b, a2)) {
            return true;
        }
    }
    return strictlyBetween(a1, a2, b1) != strictlyBetween(a1, a2, b2);
}

// The vertex strictly between lo and hi (hi may be the ring size, standing for
// 0) farthest from the segment ring[lo] ring[hi], ties to the earlier one.
size_t farthestFrom(const std::vector<Point64>& ring, size_t lo, size_t hi, double* distance) {
    const size_t n = ring.size();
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
    if (distance != nullptr) {
        *distance = farthest;
    }
    return farthestIndex;
}

// Marks in keep[] the vertices Douglas-Peucker retains between the kept
// indices first and last of ring (last may be ring.size(), standing for ring[0]).
void douglasPeucker(const std::vector<Point64>& ring, size_t first, size_t last, double tolerance,
                    std::vector<char>& keep) {
    std::vector<std::pair<size_t, size_t>> stack;
    stack.emplace_back(first, last);
    while (!stack.empty()) {
        const auto [lo, hi] = stack.back();
        stack.pop_back();
        if (hi <= lo + 1) {
            continue;
        }
        double farthest = 0.0;
        const size_t farthestIndex = farthestFrom(ring, lo, hi, &farthest);
        if (farthest > tolerance) {
            keep[farthestIndex] = 1;
            stack.emplace_back(lo, farthestIndex);
            stack.emplace_back(farthestIndex, hi);
        }
    }
}

// The kept vertices of a ring, in order.
std::vector<Point64> keptPoints(const std::vector<Point64>& ring, const std::vector<char>& keep) {
    std::vector<Point64> kept;
    for (size_t i = 0; i < ring.size(); ++i) {
        if (keep[i]) {
            kept.push_back(ring[i]);
        }
    }
    return kept;
}

// The collapse rule: a simplified ring is acceptable when it keeps at least 3
// vertices with a turn (what the normalising pass leaves) and an area of the
// input ring's sign.
bool ringAcceptable(const std::vector<Point64>& ring, const std::vector<char>& keep) {
    const std::vector<Point64> kept = keptPoints(ring, keep);
    const size_t n = kept.size();
    if (n < 3) {
        return false;
    }
    size_t turning = 0;
    for (size_t i = 0; i < n; ++i) {
        if (turnAt(kept[(i + n - 1) % n], kept[i], kept[(i + 1) % n]) != 0) {
            ++turning;
        }
    }
    const int sign = signOf(twiceArea(kept));
    return turning >= 3 && sign != 0 && sign == signOf(twiceArea(ring));
}

// A local copy of fragment_merge's normaliseRing() (src/pipeline/detail/
// fragment_merge.cpp); a change to the rule there is made here too, and the
// other way round. The ring as that function leaves it: every vertex without
// a turn (tested against its neighbours in @p ring) removed, and rotated to
// start at the topmost-then-leftmost vertex.
std::vector<Point64> normalRing(const std::vector<Point64>& ring) {
    const size_t n = ring.size();
    std::vector<Point64> kept;
    for (size_t i = 0; i < n; ++i) {
        if (turnAt(ring[(i + n - 1) % n], ring[i], ring[(i + 1) % n]) != 0) {
            kept.push_back(ring[i]);
        }
    }
    if (!kept.empty()) {
        std::rotate(kept.begin(), std::min_element(kept.begin(), kept.end(), topLeftBefore), kept.end());
    }
    return kept;
}

// For every vertex, whether it lies inside (not at an end of) an edge of the
// polygon other than its own two: a contact the input holds once as a
// coordinate, as a normalised ring leaves it where it runs straight through.
// The edges are listed in a uniform grid, each in the cells of its bounding
// box, about one cell per vertex; each vertex is tested against its own cell.
std::vector<std::vector<char>> verticesInsideEdges(const std::vector<std::vector<Point64>>& rings) {
    int64_t minX = std::numeric_limits<int64_t>::max();
    int64_t minY = minX;
    int64_t maxX = std::numeric_limits<int64_t>::min();
    int64_t maxY = maxX;
    size_t count = 0;
    for (const std::vector<Point64>& ring : rings) {
        for (const Point64& p : ring) {
            minX = std::min(minX, p.x);
            minY = std::min(minY, p.y);
            maxX = std::max(maxX, p.x);
            maxY = std::max(maxY, p.y);
        }
        count += ring.size();
    }
    const double area = (static_cast<double>(maxX - minX) + 1.0) * (static_cast<double>(maxY - minY) + 1.0);
    const auto cell = static_cast<int64_t>(
        std::max(std::ceil(std::sqrt(area / static_cast<double>(std::max<size_t>(count, 1)))), 1.0));
    const int64_t columns = (maxX - minX) / cell + 1;
    const int64_t rows = (maxY - minY) / cell + 1;
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> cells(static_cast<size_t>(columns * rows));
    for (size_t r = 0; r < rings.size(); ++r) {
        const std::vector<Point64>& ring = rings[r];
        for (size_t i = 0; i < ring.size(); ++i) {
            const Point64& a = ring[i];
            const Point64& b = ring[(i + 1) % ring.size()];
            for (int64_t cy = (std::min(a.y, b.y) - minY) / cell; cy <= (std::max(a.y, b.y) - minY) / cell; ++cy) {
                for (int64_t cx = (std::min(a.x, b.x) - minX) / cell; cx <= (std::max(a.x, b.x) - minX) / cell;
                     ++cx) {
                    cells[static_cast<size_t>(cy * columns + cx)].emplace_back(static_cast<uint32_t>(r),
                                                                               static_cast<uint32_t>(i));
                }
            }
        }
    }
    std::vector<std::vector<char>> inside(rings.size());
    for (size_t r = 0; r < rings.size(); ++r) {
        const std::vector<Point64>& ring = rings[r];
        const size_t n = ring.size();
        inside[r].assign(n, 0);
        for (size_t i = 0; i < n; ++i) {
            const Point64& p = ring[i];
            const size_t c = static_cast<size_t>(((p.y - minY) / cell) * columns + (p.x - minX) / cell);
            for (const auto& [er, ei] : cells[c]) {
                if (er == r && (ei == i || ei == (i + n - 1) % n)) {
                    continue;
                }
                const std::vector<Point64>& edgeRing = rings[er];
                if (insideSegment(p, edgeRing[ei], edgeRing[(ei + 1) % edgeRing.size()])) {
                    inside[r][i] = 1;
                    break;
                }
            }
        }
    }
    return inside;
}

struct Segment {
    int32_t ring;
    uint32_t lo; // ring index of the first vertex
    uint32_t hi; // ring index of the last vertex; the ring size stands for 0
    bool alive;
};

struct VertexRef {
    int32_t ring;
    uint32_t index;
};

// Refines a plain Douglas-Peucker result until it keeps the polygon's topology.
// Every kept segment (a "shortcut" when it replaces input vertices) is checked
// against the kept segments and vertices near it, found through a uniform
// grid. A shortcut that crosses another segment, shares a stretch with one,
// passes through a kept vertex, makes a strand cross another at a contact
// point, or sweeps over a kept vertex (the region between it and the input
// chain it replaces holds one) is split at its farthest vertex, and both halves
// are simplified again. Every split keeps one more input vertex, so the
// refinement ends; at worst a ring is as traced, and the input is valid.
class TopologyRefiner {
public:
    TopologyRefiner(const std::vector<std::vector<Point64>>& rings, std::vector<std::vector<char>>& keep,
                    const std::vector<Point64>& repeated, double tolerance)
        : rings_(rings), keep_(keep), tolerance_(tolerance), reach_(tolerance * (1.0 + 1e-12) + 1e-9),
          margin_(static_cast<int64_t>(std::ceil(tolerance)) + 1) {
        buildContacts(repeated);
        buildGrid();
    }

    // Refines, then applies the collapse rule (a ring that would end below a
    // triangle of the input's orientation is kept as traced), and refines again
    // after any such restore, until neither changes anything.
    void run() {
        for (;;) {
            refine();
            bool restored = false;
            for (size_t r = 0; r < rings_.size(); ++r) {
                if (!ringAcceptable(rings_[r], keep_[r]) && restoreRing(static_cast<int32_t>(r))) {
                    restored = true;
                }
            }
            if (!restored) {
                return;
            }
        }
    }

private:
    size_t ringSize(int32_t r) const { return rings_[static_cast<size_t>(r)].size(); }
    const Point64& point(int32_t r, size_t i) const {
        const std::vector<Point64>& ring = rings_[static_cast<size_t>(r)];
        return ring[i % ring.size()];
    }
    const Point64& first(uint32_t s) const { return point(segments_[s].ring, segments_[s].lo); }
    const Point64& last(uint32_t s) const { return point(segments_[s].ring, segments_[s].hi); }
    bool isShortcut(uint32_t s) const { return segments_[s].hi - segments_[s].lo > 1; }

    void buildContacts(const std::vector<Point64>& repeated) {
        contactOf_.resize(rings_.size());
        std::vector<uint32_t> counts(repeated.size() + 1, 0);
        for (size_t r = 0; r < rings_.size(); ++r) {
            const std::vector<Point64>& ring = rings_[r];
            contactOf_[r].assign(ring.size(), -1);
            for (size_t i = 0; i < ring.size(); ++i) {
                const auto it = std::lower_bound(repeated.begin(), repeated.end(), ring[i], lessXY);
                if (it != repeated.end() && *it == ring[i]) {
                    const auto id = static_cast<int32_t>(it - repeated.begin());
                    contactOf_[r][i] = id;
                    ++counts[static_cast<size_t>(id) + 1];
                }
            }
        }
        contactFirst_.assign(repeated.size() + 1, 0);
        for (size_t k = 1; k < counts.size(); ++k) {
            contactFirst_[k] = contactFirst_[k - 1] + counts[k];
        }
        contactMembers_.resize(contactFirst_.back());
        std::vector<uint32_t> fill(contactFirst_.begin(), contactFirst_.end() - 1);
        for (size_t r = 0; r < rings_.size(); ++r) {
            for (size_t i = 0; i < rings_[r].size(); ++i) {
                const int32_t id = contactOf_[r][i];
                if (id >= 0) {
                    contactMembers_[fill[static_cast<size_t>(id)]++] =
                        VertexRef{static_cast<int32_t>(r), static_cast<uint32_t>(i)};
                }
            }
        }
    }

    // A grid over the polygon's extent with about one cell per kept vertex, the
    // cells no smaller than the tolerance. Segments are listed in every cell
    // within margin_ (more than the tolerance) of them and vertices in their
    // own cell, so the cell of a point lists every segment that can meet or
    // sweep over it.
    void buildGrid() {
        int64_t minX = std::numeric_limits<int64_t>::max();
        int64_t minY = minX;
        int64_t maxX = std::numeric_limits<int64_t>::min();
        int64_t maxY = maxX;
        size_t keptCount = 0;
        for (size_t r = 0; r < rings_.size(); ++r) {
            for (size_t i = 0; i < rings_[r].size(); ++i) {
                const Point64& p = rings_[r][i];
                minX = std::min(minX, p.x);
                minY = std::min(minY, p.y);
                maxX = std::max(maxX, p.x);
                maxY = std::max(maxY, p.y);
                keptCount += keep_[r][i] ? 1 : 0;
            }
        }
        const double area = (static_cast<double>(maxX - minX) + 1.0) * (static_cast<double>(maxY - minY) + 1.0);
        const double side =
            std::max({std::ceil(std::sqrt(area / static_cast<double>(std::max<size_t>(keptCount, 1)))),
                      std::ceil(tolerance_), 1.0});
        cell_ = static_cast<int64_t>(side);
        originX_ = minX;
        originY_ = minY;
        columns_ = (maxX - minX) / cell_ + 1;
        rows_ = (maxY - minY) / cell_ + 1;
        segmentCells_.resize(static_cast<size_t>(columns_ * rows_));
        vertexCells_.resize(static_cast<size_t>(columns_ * rows_));

        outSegment_.resize(rings_.size());
        inSegment_.resize(rings_.size());
        for (size_t r = 0; r < rings_.size(); ++r) {
            const size_t n = rings_[r].size();
            outSegment_[r].assign(n, kNone);
            inSegment_[r].assign(n, kNone);
            size_t previous = 0; // keep_[r][0] is always set
            addVertex(static_cast<int32_t>(r), 0);
            for (size_t i = 1; i < n; ++i) {
                if (keep_[r][i]) {
                    addVertex(static_cast<int32_t>(r), i);
                    addSegment(static_cast<int32_t>(r), previous, i);
                    previous = i;
                }
            }
            addSegment(static_cast<int32_t>(r), previous, n);
        }
    }

    int64_t cellX(int64_t x) const {
        const int64_t d = x - originX_;
        return d < 0 ? 0 : std::min(d / cell_, columns_ - 1);
    }
    int64_t cellY(int64_t y) const {
        const int64_t d = y - originY_;
        return d < 0 ? 0 : std::min(d / cell_, rows_ - 1);
    }
    size_t cellOf(const Point64& p) const { return static_cast<size_t>(cellY(p.y) * columns_ + cellX(p.x)); }

    // Visits once each cell of a superset of the cells within @p margin of
    // segment ab, column by column.
    template <class Visit>
    void forEachCell(const Point64& a, const Point64& b, int64_t margin, Visit visit) const {
        const int64_t xMin = std::min(a.x, b.x);
        const int64_t xMax = std::max(a.x, b.x);
        const int64_t c0 = cellX(xMin - margin);
        const int64_t c1 = cellX(xMax + margin);
        for (int64_t cx = c0; cx <= c1; ++cx) {
            const int64_t x0 = originX_ + cx * cell_;
            const int64_t lo = std::max(x0 - margin, xMin);
            const int64_t hi = std::min(x0 + cell_ + margin, xMax);
            double yLo = static_cast<double>(std::min(a.y, b.y));
            double yHi = static_cast<double>(std::max(a.y, b.y));
            if (a.x != b.x && lo <= hi) {
                const double slope = static_cast<double>(b.y - a.y) / static_cast<double>(b.x - a.x);
                const double y1 = static_cast<double>(a.y) + slope * static_cast<double>(lo - a.x);
                const double y2 = static_cast<double>(a.y) + slope * static_cast<double>(hi - a.x);
                yLo = std::min(y1, y2);
                yHi = std::max(y1, y2);
            }
            const int64_t r0 = cellY(static_cast<int64_t>(std::floor(yLo)) - margin);
            const int64_t r1 = cellY(static_cast<int64_t>(std::ceil(yHi)) + margin);
            for (int64_t cy = r0; cy <= r1; ++cy) {
                visit(static_cast<size_t>(cy * columns_ + cx));
            }
        }
    }

    void addVertex(int32_t r, size_t i) {
        vertexCells_[cellOf(point(r, i))].push_back(VertexRef{r, static_cast<uint32_t>(i)});
    }

    void addSegment(int32_t r, size_t lo, size_t hi) {
        const auto id = static_cast<uint32_t>(segments_.size());
        segments_.push_back(Segment{r, static_cast<uint32_t>(lo), static_cast<uint32_t>(hi), true});
        queued_.push_back(0);
        stamp_.push_back(0);
        outSegment_[static_cast<size_t>(r)][lo] = id;
        inSegment_[static_cast<size_t>(r)][hi % ringSize(r)] = id;
        forEachCell(first(id), last(id), margin_, [&](size_t cell) { segmentCells_[cell].push_back(id); });
        enqueue(id);
    }

    void enqueue(uint32_t s) {
        if (segments_[s].alive && !queued_[s]) {
            queued_[s] = 1;
            work_.push_back(s);
        }
    }

    // A newly kept vertex may lie in a region a checked shortcut sweeps over,
    // so the shortcuts within reach of it are checked again.
    void recheckAround(int32_t r, size_t i) {
        const Point64& p = point(r, i);
        for (uint32_t t : segmentCells_[cellOf(p)]) {
            if (segments_[t].alive && !queued_[t] && isShortcut(t) &&
                distanceToSegment(p, first(t), last(t)) <= reach_) {
                enqueue(t);
            }
        }
    }

    // Replaces segment s by the segments between the vertices kept in its span
    // once @p mark has kept more of them.
    template <class Mark>
    void replaceSegment(uint32_t s, Mark mark) {
        const Segment seg = segments_[s];
        segments_[s].alive = false;
        std::vector<char>& keep = keep_[static_cast<size_t>(seg.ring)];
        mark(keep);
        std::vector<size_t> added;
        size_t previous = seg.lo;
        for (size_t i = seg.lo + 1; i < seg.hi; ++i) {
            if (keep[i]) {
                added.push_back(i);
                addVertex(seg.ring, i);
                addSegment(seg.ring, previous, i);
                previous = i;
            }
        }
        addSegment(seg.ring, previous, seg.hi);
        for (size_t i : added) {
            recheckAround(seg.ring, i);
        }
    }

    // Keeps the farthest vertex of shortcut s and simplifies both halves again.
    void split(uint32_t s) {
        const Segment seg = segments_[s];
        const std::vector<Point64>& ring = rings_[static_cast<size_t>(seg.ring)];
        replaceSegment(s, [&](std::vector<char>& keep) {
            const size_t m = farthestFrom(ring, seg.lo, seg.hi, nullptr);
            keep[m] = 1;
            douglasPeucker(ring, seg.lo, m, tolerance_, keep);
            douglasPeucker(ring, m, seg.hi, tolerance_, keep);
        });
    }

    // Keeps every vertex of ring r; false when it already did.
    bool restoreRing(int32_t r) {
        const size_t n = ringSize(r);
        std::vector<uint32_t> shortcuts;
        for (size_t i = 0; i < n;) {
            const uint32_t s = outSegment_[static_cast<size_t>(r)][i];
            if (isShortcut(s)) {
                shortcuts.push_back(s);
            }
            i = segments_[s].hi;
        }
        for (uint32_t s : shortcuts) {
            const Segment seg = segments_[s];
            replaceSegment(s, [&](std::vector<char>& keep) {
                std::fill(keep.begin() + seg.lo + 1, keep.begin() + seg.hi, static_cast<char>(1));
            });
        }
        return !shortcuts.empty();
    }

    void refine() {
        while (!work_.empty()) {
            const uint32_t s = work_.front();
            work_.pop_front();
            queued_[s] = 0;
            if (!segments_[s].alive) {
                continue;
            }
            const uint32_t target = findConflict(s);
            if (target != kNone) {
                split(target);
                enqueue(s); // when s was not the one split, it is checked again
            }
        }
    }

    // The shortcut to split for the first conflict of segment s, or kNone.
    uint32_t findConflict(uint32_t s) {
        const Segment seg = segments_[s];
        const Point64 a = first(s);
        const Point64 b = last(s);
        if (isShortcut(s) && a == b) {
            return s;
        }
        uint32_t target = kNone;
        ++stampNow_;
        forEachCell(a, b, 1, [&](size_t cell) {
            const std::vector<uint32_t>& listed = segmentCells_[cell];
            for (size_t k = 0; target == kNone && k < listed.size(); ++k) {
                const uint32_t t = listed[k];
                if (t == s || !segments_[t].alive || stamp_[t] == stampNow_) {
                    continue;
                }
                stamp_[t] = stampNow_;
                target = pairConflict(s, t);
            }
        });
        if (target != kNone) {
            return target;
        }
        for (const size_t i : {static_cast<size_t>(seg.lo), seg.hi % ringSize(seg.ring)}) {
            target = contactConflict(VertexRef{seg.ring, static_cast<uint32_t>(i)});
            if (target != kNone) {
                return target;
            }
        }
        if (isShortcut(s) && sweepsOverVertex(s)) {
            return s;
        }
        return kNone;
    }

    Direction towardsPrevious(const VertexRef& v) const {
        return directionOf(point(v.ring, v.index), first(inSegment_[static_cast<size_t>(v.ring)][v.index]));
    }
    Direction towardsNext(const VertexRef& v) const {
        return directionOf(point(v.ring, v.index), last(outSegment_[static_cast<size_t>(v.ring)][v.index]));
    }

    // The first shortcut of the two segments at kept vertex v; kNone when both
    // are input edges.
    uint32_t shortcutAt(const VertexRef& v) const {
        const uint32_t in = inSegment_[static_cast<size_t>(v.ring)][v.index];
        const uint32_t out = outSegment_[static_cast<size_t>(v.ring)][v.index];
        return isShortcut(in) ? in : (isShortcut(out) ? out : kNone);
    }

    // Kept vertex v lies inside the input edge ab: its strand must stay on one
    // side of the edge.
    uint32_t strandAcrossEdge(const VertexRef& v, const Point64& a, const Point64& b) const {
        const Point64& p = point(v.ring, v.index);
        if (strandsConflict(directionOf(p, a), directionOf(p, b), towardsPrevious(v), towardsNext(v))) {
            return shortcutAt(v);
        }
        return kNone;
    }

    // Segments s and t: a proper crossing, a shared stretch, or a kept vertex
    // of one inside the other. Two input edges never conflict.
    uint32_t pairConflict(uint32_t s, uint32_t t) const {
        const bool sShort = isShortcut(s);
        const bool tShort = isShortcut(t);
        if (!sShort && !tShort) {
            return kNone;
        }
        const Point64 a = first(s);
        const Point64 b = last(s);
        const Point64 c = first(t);
        const Point64 d = last(t);
        const int o1 = orientation(a, b, c);
        const int o2 = orientation(a, b, d);
        const int o3 = orientation(c, d, a);
        const int o4 = orientation(c, d, b);
        if (o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0) {
            return collinearOverlap(a, b, c, d) ? (sShort ? s : t) : kNone;
        }
        if (o1 * o2 < 0 && o3 * o4 < 0) {
            return sShort ? s : t;
        }
        const Segment& ss = segments_[s];
        const Segment& ts = segments_[t];
        const VertexRef tEnds[2] = {{ts.ring, ts.lo}, {ts.ring, static_cast<uint32_t>(ts.hi % ringSize(ts.ring))}};
        const VertexRef sEnds[2] = {{ss.ring, ss.lo}, {ss.ring, static_cast<uint32_t>(ss.hi % ringSize(ss.ring))}};
        for (const VertexRef& v : tEnds) {
            if (insideSegment(point(v.ring, v.index), a, b)) {
                const uint32_t target = sShort ? s : strandAcrossEdge(v, a, b);
                if (target != kNone) {
                    return target;
                }
            }
        }
        for (const VertexRef& v : sEnds) {
            if (insideSegment(point(v.ring, v.index), c, d)) {
                const uint32_t target = tShort ? t : strandAcrossEdge(v, c, d);
                if (target != kNone) {
                    return target;
                }
            }
        }
        return kNone;
    }

    // At a contact point (a coordinate the polygon holds more than once), the
    // strand through kept vertex v must neither cross nor share a segment with
    // any other strand through the point.
    uint32_t contactConflict(const VertexRef& v) const {
        const int32_t id = contactOf_[static_cast<size_t>(v.ring)][v.index];
        if (id < 0) {
            return kNone;
        }
        const Direction v1 = towardsPrevious(v);
        const Direction v2 = towardsNext(v);
        for (uint32_t k = contactFirst_[static_cast<size_t>(id)]; k < contactFirst_[static_cast<size_t>(id) + 1];
             ++k) {
            const VertexRef& w = contactMembers_[k];
            if (w.ring == v.ring && w.index == v.index) {
                continue;
            }
            if (strandsConflict(v1, v2, towardsPrevious(w), towardsNext(w))) {
                uint32_t target = shortcutAt(v);
                if (target == kNone) {
                    target = shortcutAt(w);
                }
                if (target != kNone) {
                    return target;
                }
            }
        }
        return kNone;
    }

    // Whether a kept vertex other than the shortcut's ends lies in the closed
    // region between shortcut s and the input chain it replaces (even-odd, so a
    // chain crossing its shortcut counts both lobes). The chain lies within the
    // tolerance of s, so only the kept vertices within reach of s are tested.
    bool sweepsOverVertex(uint32_t s) const {
        const Segment seg = segments_[s];
        const Point64 a = first(s);
        const Point64 b = last(s);
        int64_t minX = a.x;
        int64_t maxX = a.x;
        int64_t minY = a.y;
        int64_t maxY = a.y;
        for (size_t i = seg.lo + 1; i < seg.hi; ++i) {
            const Point64& p = point(seg.ring, i);
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        minX = std::min(minX, b.x);
        maxX = std::max(maxX, b.x);
        minY = std::min(minY, b.y);
        maxY = std::max(maxY, b.y);
        bool found = false;
        forEachCell(a, b, margin_, [&](size_t cell) {
            const std::vector<VertexRef>& listed = vertexCells_[cell];
            for (size_t k = 0; !found && k < listed.size(); ++k) {
                const Point64& p = point(listed[k].ring, listed[k].index);
                if (p == a || p == b || p.x < minX || p.x > maxX || p.y < minY || p.y > maxY ||
                    distanceToSegment(p, a, b) > reach_) {
                    continue;
                }
                found = inClosedSweep(p, seg);
            }
        });
        return found;
    }

    bool inClosedSweep(const Point64& p, const Segment& seg) const {
        const Point64& a = point(seg.ring, seg.lo);
        if (onSegment(p, a, point(seg.ring, seg.hi))) {
            return true;
        }
        bool inside = false;
        for (size_t i = seg.lo; i <= seg.hi; ++i) {
            // The chain's edges, then the closing edge from its last vertex
            // back to a along the shortcut.
            const Point64& u = point(seg.ring, i);
            const Point64& w = i < seg.hi ? point(seg.ring, i + 1) : a;
            if (i < seg.hi && onSegment(p, u, w)) {
                return true;
            }
            if ((u.y > p.y) == (w.y > p.y)) {
                continue;
            }
            const int o = orientation(u, w, p);
            if (w.y > u.y ? o > 0 : o < 0) {
                inside = !inside;
            }
        }
        return inside;
    }

    const std::vector<std::vector<Point64>>& rings_;
    std::vector<std::vector<char>>& keep_;
    const double tolerance_;
    const double reach_;   // the tolerance, widened for rounding
    const int64_t margin_; // the grid margin around a segment, beyond the tolerance

    std::vector<std::vector<int32_t>> contactOf_; // per vertex, its contact id or -1
    std::vector<uint32_t> contactFirst_;           // per contact id, its first member
    std::vector<VertexRef> contactMembers_;

    std::vector<Segment> segments_;
    std::vector<std::vector<uint32_t>> outSegment_; // per kept vertex, the segment leaving it
    std::vector<std::vector<uint32_t>> inSegment_;  // per kept vertex, the segment reaching it
    std::vector<char> queued_;
    std::vector<uint64_t> stamp_;
    uint64_t stampNow_ = 0;
    std::deque<uint32_t> work_;

    int64_t originX_ = 0;
    int64_t originY_ = 0;
    int64_t cell_ = 1;
    int64_t columns_ = 1;
    int64_t rows_ = 1;
    std::vector<std::vector<uint32_t>> segmentCells_;
    std::vector<std::vector<VertexRef>> vertexCells_;
};

} // namespace

Polygon simplifyPolygon(const Polygon& polygon, double toleranceLevel0Px) {
    if (!std::isfinite(toleranceLevel0Px)) {
        throw InvalidArgumentError("simplifyPolygon: the tolerance must be finite");
    }
    if (toleranceLevel0Px <= 0.0 || polygon.isEmpty()) {
        return polygon;
    }
    {
        // The precondition of the exact integer tests below, checked in every
        // build: beyond it the cross products overflow int64.
        const Rect64 extent = polygon.boundingBox();
        constexpr int64_t kLimit = int64_t{1} << 31;
        if (extent.x < 0 || extent.y < 0 || extent.width >= kLimit - extent.x ||
            extent.height >= kLimit - extent.y) {
            throw InvalidArgumentError("simplifyPolygon: coordinates must be non-negative and below 2^31");
        }
    }

    // Every ring, rotated to start at its topmost-then-leftmost vertex.
    const int32_t ringCount = polygon.ringCount();
    std::vector<std::vector<Point64>> rings(static_cast<size_t>(ringCount));
    std::vector<Point64> all;
    for (int32_t r = 0; r < ringCount; ++r) {
        std::vector<Point64>& ring = rings[static_cast<size_t>(r)];
        ring.resize(static_cast<size_t>(polygon.ringPointCount(r)));
        polygon.ringPoints(r, ring.data(), static_cast<int64_t>(ring.size()));
        std::rotate(ring.begin(), std::min_element(ring.begin(), ring.end(), topLeftBefore), ring.end());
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
    std::vector<Point64>().swap(all);

    // The contact points: repeated coordinates, and vertices lying inside an
    // edge of the polygon (a contact the input holds once as a coordinate).
    std::vector<std::vector<char>> contact = verticesInsideEdges(rings);
    for (size_t r = 0; r < rings.size(); ++r) {
        for (size_t i = 0; i < rings[r].size(); ++i) {
            if (std::binary_search(repeated.begin(), repeated.end(), rings[r][i], lessXY)) {
                contact[r][i] = 1;
            }
        }
    }

    // The plain pass: Douglas-Peucker between the fixed vertices of each ring.
    std::vector<std::vector<char>> keep(static_cast<size_t>(ringCount));
    for (size_t r = 0; r < rings.size(); ++r) {
        const std::vector<Point64>& ring = rings[r];
        const size_t n = ring.size();
        std::vector<char>& kept = keep[r];
        kept.assign(contact[r].begin(), contact[r].end());
        kept[0] = 1;
        const auto fixedCount = static_cast<size_t>(std::count(kept.begin(), kept.end(), static_cast<char>(1)));
        // The vertex farthest from ring[0] (ties to the earlier one), among the
        // non-contact vertices when @p nonContactOnly.
        const auto farthestFromStart = [&](bool nonContactOnly) {
            double farthest = -1.0;
            size_t farthestIndex = n;
            for (size_t i = 1; i < n; ++i) {
                if (nonContactOnly && contact[r][i]) {
                    continue;
                }
                const double d = squaredDistance(ring[i], ring[0]);
                if (d > farthest) {
                    farthest = d;
                    farthestIndex = i;
                }
            }
            return farthestIndex;
        };
        if (fixedCount == 1) {
            kept[farthestFromStart(false)] = 1;
        }
        // Every ring keeps a vertex that is not a contact point, when it has
        // one: the position of such a vertex against every other ring fixes
        // the ring's containment, which strand tests at contacts alone do not.
        bool keepsNonContact = false;
        for (size_t i = 0; i < n && !keepsNonContact; ++i) {
            keepsNonContact = kept[i] && !contact[r][i];
        }
        if (!keepsNonContact) {
            const size_t index = farthestFromStart(true);
            if (index < n) {
                kept[index] = 1;
            }
        }
        std::vector<size_t> fixedIndices;
        for (size_t i = 0; i < n; ++i) {
            if (kept[i]) {
                fixedIndices.push_back(i);
            }
        }
        for (size_t k = 0; k < fixedIndices.size(); ++k) {
            const size_t last = k + 1 < fixedIndices.size() ? fixedIndices[k + 1] : n;
            douglasPeucker(ring, fixedIndices[k], last, toleranceLevel0Px, kept);
        }
        // The collapse rule, before the refinement sees the ring.
        if (!ringAcceptable(ring, kept)) {
            std::fill(kept.begin(), kept.end(), static_cast<char>(1));
        }
    }

    TopologyRefiner(rings, keep, repeated, toleranceLevel0Px).run();

    // The normalising pass: no vertex without a turn, each ring from its
    // topmost-then-leftmost vertex, the outer rings first in their order, then
    // the holes ordered by first vertex.
    std::vector<std::vector<Point64>> outRings(rings.size());
    std::vector<size_t> order(rings.size());
    for (size_t r = 0; r < rings.size(); ++r) {
        outRings[r] = normalRing(keptPoints(rings[r], keep[r]));
        if (outRings[r].size() < 3) {
            throw InvalidArgumentError("simplifyPolygon: a ring has no area");
        }
        order[r] = r;
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) {
        const bool xHole = polygon.ringIsHole(static_cast<int32_t>(x));
        const bool yHole = polygon.ringIsHole(static_cast<int32_t>(y));
        if (xHole != yHole) {
            return !xHole;
        }
        return xHole && topLeftBefore(outRings[x].front(), outRings[y].front());
    });
    Polygon result;
    for (size_t r : order) {
        result.addRing(outRings[r].data(), static_cast<int64_t>(outRings[r].size()),
                       polygon.ringIsHole(static_cast<int32_t>(r)));
    }
    return result;
}

} // namespace slideio::processor::detail
