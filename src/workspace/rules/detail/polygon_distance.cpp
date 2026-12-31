// Requirements: UR-SPA-1, UR-STG-14
#include "polygon_distance.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace slideio::processor::detail {

namespace {

struct Vertex {
    double x;
    double y;
};

struct Edge {
    Vertex p;
    Vertex q;
};

// The edges of every ring, each ring closed. Every vertex is the start of exactly one edge;
// a ring of one point would give one edge of zero length.
std::vector<Edge> edgesOf(const Polygon& polygon) {
    std::vector<Edge> edges;
    std::vector<Point64> points;
    for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
        points.resize(static_cast<size_t>(polygon.ringPointCount(ring)));
        polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
        for (size_t i = 0; i < points.size(); ++i) {
            const Point64& p = points[i];
            const Point64& q = points[(i + 1) % points.size()];
            edges.push_back({{static_cast<double>(p.x), static_cast<double>(p.y)},
                             {static_cast<double>(q.x), static_cast<double>(q.y)}});
        }
    }
    return edges;
}

// Twice the signed area of (e.p, e.q, v): 0 when v is on the edge's line, and of opposite
// signs on its two sides.
double side(const Edge& e, const Vertex& v) {
    return (e.q.x - e.p.x) * (v.y - e.p.y) - (e.q.y - e.p.y) * (v.x - e.p.x);
}

// True when v itself lies inside the region by the even-odd rule, or on any of its edges.
// Polygon::contains() tests the centre of pixel v instead, which can be inside when v is not.
bool insideOrOn(const Vertex& v, const std::vector<Edge>& edges) {
    bool inside = false;
    for (const Edge& e : edges) {
        const double s = side(e, v);
        if (s == 0.0 && v.x >= std::min(e.p.x, e.q.x) && v.x <= std::max(e.p.x, e.q.x) &&
            v.y >= std::min(e.p.y, e.q.y) && v.y <= std::max(e.p.y, e.q.y)) {
            return true;
        }
        // The ray from v towards +x crosses the edge: the half-open test in y counts a
        // vertex on the ray once, and s has the sign of the edge's y direction when the
        // crossing is to the right of v.
        if ((e.p.y > v.y) != (e.q.y > v.y) && (s > 0.0) == (e.q.y > e.p.y)) {
            inside = !inside;
        }
    }
    return inside;
}

bool anyVertexInsideOrOn(const std::vector<Edge>& vertices, const std::vector<Edge>& region) {
    for (const Edge& e : vertices) {
        if (insideOrOn(e.p, region)) {
            return true;
        }
    }
    return false;
}

// The square of the distance from v to the segment e.
double squaredDistance(const Vertex& v, const Edge& e) {
    const double dx = e.q.x - e.p.x;
    const double dy = e.q.y - e.p.y;
    const double px = v.x - e.p.x;
    const double py = v.y - e.p.y;
    const double squaredLength = dx * dx + dy * dy;
    const double along = px * dx + py * dy;
    if (along <= 0.0) { // before e.p, or a segment of zero length
        return px * px + py * py;
    }
    if (along >= squaredLength) {
        const double qx = v.x - e.q.x;
        const double qy = v.y - e.q.y;
        return qx * qx + qy * qy;
    }
    const double s = side(e, v);
    return s * s / squaredLength;
}

// True when the segments cross at a point inside both. Segments that meet at an end or
// overlap have an end of one on the other, which squaredDistance() finds.
bool crossProperly(const Edge& a, const Edge& b) {
    const double ap = side(b, a.p);
    const double aq = side(b, a.q);
    const double bp = side(a, b.p);
    const double bq = side(a, b.q);
    return ((ap < 0.0 && aq > 0.0) || (ap > 0.0 && aq < 0.0)) &&
           ((bp < 0.0 && bq > 0.0) || (bp > 0.0 && bq < 0.0));
}

double squaredDistance(const Edge& a, const Edge& b) {
    if (crossProperly(a, b)) {
        return 0.0;
    }
    return std::min({squaredDistance(a.p, b), squaredDistance(a.q, b), squaredDistance(b.p, a),
                     squaredDistance(b.q, a)});
}

// The gap between [a0, a1] and [b0, b1]; 0 when they overlap or touch.
double gap(int64_t a0, int64_t a1, int64_t b0, int64_t b1) {
    return std::max({0.0, static_cast<double>(b0) - static_cast<double>(a1),
                     static_cast<double>(a0) - static_cast<double>(b1)});
}

} // namespace

double edgeDistance(const Polygon& a, const Polygon& b) {
    const std::vector<Edge> edgesA = edgesOf(a);
    const std::vector<Edge> edgesB = edgesOf(b);
    if (anyVertexInsideOrOn(edgesA, edgesB) || anyVertexInsideOrOn(edgesB, edgesA)) {
        return 0.0;
    }
    double smallest = std::numeric_limits<double>::infinity();
    for (const Edge& ea : edgesA) {
        for (const Edge& eb : edgesB) {
            smallest = std::min(smallest, squaredDistance(ea, eb));
            if (smallest == 0.0) {
                return 0.0;
            }
        }
    }
    return std::sqrt(smallest);
}

double boxDistance(const Rect64& a, const Rect64& b) {
    const double dx = gap(a.x, a.right(), b.x, b.right());
    const double dy = gap(a.y, a.bottom(), b.y, b.bottom());
    return std::sqrt(dx * dx + dy * dy);
}

} // namespace slideio::processor::detail
