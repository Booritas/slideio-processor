// Requirements: UR-SEG-4
#include "polygon_validity.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace slideio::processor::testsupport {

namespace {

using Ring = std::vector<Point64>;

Ring ringOf(const Polygon& polygon, int32_t index) {
    Ring ring(static_cast<size_t>(polygon.ringPointCount(index)));
    polygon.ringPoints(index, ring.data(), static_cast<int64_t>(ring.size()));
    return ring;
}

// Coordinates in these tests are small, so the products fit int64.
int64_t cross(Point64 o, Point64 a, Point64 b) {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

int sign(int64_t v) {
    return v > 0 ? 1 : (v < 0 ? -1 : 0);
}

bool onSegment(Point64 p, Point64 a, Point64 b) {
    return cross(a, b, p) == 0 && std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) &&
           std::min(a.y, b.y) <= p.y && p.y <= std::max(a.y, b.y);
}

// True when the segments cross properly or overlap along a positive length.
bool segmentsConflict(Point64 a, Point64 b, Point64 c, Point64 d) {
    const int o1 = sign(cross(a, b, c));
    const int o2 = sign(cross(a, b, d));
    const int o3 = sign(cross(c, d, a));
    const int o4 = sign(cross(c, d, b));
    if (o1 * o2 < 0 && o3 * o4 < 0) {
        return true;
    }
    if (o1 == 0 && o2 == 0) {
        // Collinear: the overlap along the dominant axis must not have length.
        const bool useX = a.x != b.x || c.x != d.x;
        const int64_t lo1 = useX ? std::min(a.x, b.x) : std::min(a.y, b.y);
        const int64_t hi1 = useX ? std::max(a.x, b.x) : std::max(a.y, b.y);
        const int64_t lo2 = useX ? std::min(c.x, d.x) : std::min(c.y, d.y);
        const int64_t hi2 = useX ? std::max(c.x, d.x) : std::max(c.y, d.y);
        return std::min(hi1, hi2) > std::max(lo1, lo2);
    }
    return false;
}

bool onRing(Point64 p, const Ring& ring) {
    for (size_t i = 0; i < ring.size(); ++i) {
        if (onSegment(p, ring[i], ring[(i + 1) % ring.size()])) {
            return true;
        }
    }
    return false;
}

// Even-odd, for a point not on the ring.
bool insideRing(Point64 p, const Ring& ring) {
    bool inside = false;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Point64 a = ring[i];
        const Point64 b = ring[(i + 1) % ring.size()];
        if ((a.y > p.y) == (b.y > p.y)) {
            continue;
        }
        const int64_t c = (b.x - a.x) * (p.y - a.y) - (p.x - a.x) * (b.y - a.y);
        if (b.y > a.y ? c > 0 : c < 0) {
            inside = !inside;
        }
    }
    return inside;
}

double twiceArea(const Ring& ring) {
    double sum = 0.0;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Point64 a = ring[i];
        const Point64 b = ring[(i + 1) % ring.size()];
        sum += static_cast<double>(a.x) * static_cast<double>(b.y) -
               static_cast<double>(b.x) * static_cast<double>(a.y);
    }
    return sum;
}

struct Ray {
    int64_t x;
    int64_t y;
};

// The angular order of two directions, counter-clockwise from ref (in [0, 2 pi)).
bool angleBefore(Ray ref, Ray a, Ray b) {
    const auto half = [&](Ray w) {
        const int64_t c = ref.x * w.y - ref.y * w.x;
        const int64_t d = ref.x * w.x + ref.y * w.y;
        return (c > 0 || (c == 0 && d > 0)) ? 0 : 1;
    };
    const int ha = half(a);
    const int hb = half(b);
    if (ha != hb) {
        return ha < hb;
    }
    return a.x * b.y - a.y * b.x > 0;
}

// True when direction v lies strictly between u1 and u2, counter-clockwise from u1.
bool inSector(Ray u1, Ray u2, Ray v) {
    return angleBefore(u1, v, u2);
}

// Two strands through one point, each given by its two outgoing directions,
// cross when the second's directions fall on opposite sides of the first.
bool strandsCross(const Ray (&a)[2], const Ray (&b)[2]) {
    return inSector(a[0], a[1], b[0]) != inSector(a[0], a[1], b[1]);
}

// Looks for a crossing at a contact point: at each vertex, the strands passing
// through it (a ring's two edges at a vertex, or an edge through its interior)
// may touch but must not interleave.
bool crossesAtContact(const std::vector<Ring>& rings) {
    std::vector<Point64> points;
    for (const Ring& ring : rings) {
        points.insert(points.end(), ring.begin(), ring.end());
    }
    std::sort(points.begin(), points.end(), [](Point64 a, Point64 b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    points.erase(std::unique(points.begin(), points.end()), points.end());
    for (const Point64& p : points) {
        std::vector<std::vector<Ray>> strands;
        for (const Ring& ring : rings) {
            const size_t n = ring.size();
            for (size_t i = 0; i < n; ++i) {
                const Point64 prev = ring[(i + n - 1) % n];
                const Point64 cur = ring[i];
                const Point64 next = ring[(i + 1) % n];
                if (cur == p) {
                    strands.push_back({{prev.x - p.x, prev.y - p.y}, {next.x - p.x, next.y - p.y}});
                } else if (!(next == p) && onSegment(p, cur, next)) {
                    strands.push_back({{cur.x - p.x, cur.y - p.y}, {next.x - p.x, next.y - p.y}});
                }
            }
        }
        for (size_t i = 0; i < strands.size(); ++i) {
            for (size_t j = i + 1; j < strands.size(); ++j) {
                const Ray a[2] = {strands[i][0], strands[i][1]};
                const Ray b[2] = {strands[j][0], strands[j][1]};
                if (strandsCross(a, b)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool fail(std::string* why, const char* text) {
    if (why != nullptr) {
        *why = text;
    }
    return false;
}

double distanceToSegment(Point64 p, Point64 a, Point64 b) {
    const double abx = static_cast<double>(b.x - a.x);
    const double aby = static_cast<double>(b.y - a.y);
    const double apx = static_cast<double>(p.x - a.x);
    const double apy = static_cast<double>(p.y - a.y);
    const double len2 = abx * abx + aby * aby;
    const double t = len2 == 0.0 ? 0.0 : std::clamp((apx * abx + apy * aby) / len2, 0.0, 1.0);
    return std::hypot(apx - t * abx, apy - t * aby);
}

} // namespace

bool polygonIsValid(const Polygon& polygon, std::string* why) {
    const int32_t count = polygon.ringCount();
    std::vector<Ring> rings;
    for (int32_t r = 0; r < count; ++r) {
        rings.push_back(ringOf(polygon, r));
        if (rings.back().size() < 3) {
            return fail(why, "a ring has fewer than 3 vertices");
        }
        if (twiceArea(rings.back()) == 0.0) {
            return fail(why, "a ring has no area");
        }
    }
    // Every pair of edges, within a ring and across rings.
    for (int32_t r = 0; r < count; ++r) {
        const Ring& ra = rings[static_cast<size_t>(r)];
        for (int32_t s = r; s < count; ++s) {
            const Ring& rb = rings[static_cast<size_t>(s)];
            for (size_t i = 0; i < ra.size(); ++i) {
                const size_t jFirst = r == s ? i + 1 : 0;
                for (size_t j = jFirst; j < rb.size(); ++j) {
                    if (segmentsConflict(ra[i], ra[(i + 1) % ra.size()], rb[j], rb[(j + 1) % rb.size()])) {
                        return fail(why, r == s ? "a ring crosses itself or shares a segment" : "two rings cross or share a segment");
                    }
                }
            }
        }
    }
    if (crossesAtContact(rings)) {
        return fail(why, "rings cross at a contact point");
    }
    // Every hole vertex that is not a contact lies inside an outer ring.
    for (int32_t h = 0; h < count; ++h) {
        if (!polygon.ringIsHole(h)) {
            continue;
        }
        for (const Point64& p : rings[static_cast<size_t>(h)]) {
            bool onOuter = false;
            bool inOuter = false;
            for (int32_t o = 0; o < count; ++o) {
                if (polygon.ringIsHole(o)) {
                    continue;
                }
                if (onRing(p, rings[static_cast<size_t>(o)])) {
                    onOuter = true;
                } else if (insideRing(p, rings[static_cast<size_t>(o)])) {
                    inOuter = true;
                }
            }
            if (!onOuter && !inOuter) {
                return fail(why, "a hole lies outside the outer rings");
            }
        }
    }
    return true;
}

double maxDeviation(const Polygon& input, const Polygon& output) {
    const double infinity = std::numeric_limits<double>::infinity();
    if (input.ringCount() != output.ringCount()) {
        return infinity;
    }
    double worst = 0.0;
    for (int32_t r = 0; r < input.ringCount(); ++r) {
        const Ring in = ringOf(input, r);
        const Ring out = ringOf(output, r);
        const size_t n = in.size();
        // A coordinate that repeats in the input makes the matching of output
        // vertices to input positions ambiguous, so the smallest deviation over
        // every matching is taken: for each start holding out[0], a dynamic
        // programme over the output vertices, each placed at one of the input
        // positions holding it, strictly after the previous one.
        std::vector<std::vector<size_t>> positions(out.size());
        for (size_t k = 0; k < out.size(); ++k) {
            for (size_t i = 0; i < n; ++i) {
                if (in[i] == out[k]) {
                    positions[k].push_back(i);
                }
            }
        }
        const auto spanDeviation = [&](size_t from, size_t to) {
            double d = 0.0;
            for (size_t i = from + 1; i < to; ++i) {
                d = std::max(d, distanceToSegment(in[i % n], in[from % n], in[to % n]));
            }
            return d;
        };
        double bestRing = infinity;
        for (size_t start : positions[0]) {
            // best[j]: the smallest deviation so far with the current output
            // vertex at unrolled input position at[j], within (start, start + n).
            std::vector<size_t> at{start};
            std::vector<double> best{0.0};
            for (size_t k = 1; k < out.size(); ++k) {
                std::vector<size_t> nextAt;
                std::vector<double> nextBest;
                for (size_t p : positions[k]) {
                    const size_t q = p > start ? p : p + n;
                    if (q >= start + n) {
                        continue;
                    }
                    double cost = infinity;
                    for (size_t j = 0; j < at.size(); ++j) {
                        if (at[j] < q && best[j] < infinity) {
                            cost = std::min(cost, std::max(best[j], spanDeviation(at[j], q)));
                        }
                    }
                    nextAt.push_back(q);
                    nextBest.push_back(cost);
                }
                at = std::move(nextAt);
                best = std::move(nextBest);
            }
            for (size_t j = 0; j < at.size(); ++j) {
                if (best[j] < infinity) {
                    bestRing = std::min(bestRing, std::max(best[j], spanDeviation(at[j], start + n)));
                }
            }
        }
        if (bestRing == infinity) {
            return infinity;
        }
        worst = std::max(worst, bestRing);
    }
    return worst;
}

} // namespace slideio::processor::testsupport
