// Requirements: UR-SEG-4, UR-SEG-5
#include "polygon_centroid.hpp"

#include <cstddef>

namespace slideio::processor::detail {

void readRing(const Polygon& polygon, int32_t ring, std::vector<Point64>& points) {
    points.resize(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
}

// Sums are taken relative to the anchor, so the shoelace products stay within double's exact
// integer range at level-0 coordinates of large slides.
void centroidOf(const Polygon& polygon, double& cx, double& cy) {
    const Point64 anchor = polygon.anchor();
    const double ax = static_cast<double>(anchor.x);
    const double ay = static_cast<double>(anchor.y);
    double twiceArea = 0.0;
    double sumX = 0.0;
    double sumY = 0.0;
    std::vector<Point64> points;
    for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
        readRing(polygon, ring, points);
        double a = 0.0;
        double x = 0.0;
        double y = 0.0;
        for (size_t i = 0; i < points.size(); ++i) {
            const Point64& p0 = points[i];
            const Point64& p1 = points[(i + 1) % points.size()];
            const double x0 = static_cast<double>(p0.x - anchor.x);
            const double y0 = static_cast<double>(p0.y - anchor.y);
            const double x1 = static_cast<double>(p1.x - anchor.x);
            const double y1 = static_cast<double>(p1.y - anchor.y);
            const double cross = x0 * y1 - x1 * y0;
            a += cross;
            x += (x0 + x1) * cross;
            y += (y0 + y1) * cross;
        }
        if ((a < 0.0) != polygon.ringIsHole(ring)) {
            a = -a;
            x = -x;
            y = -y;
        }
        twiceArea += a;
        sumX += x;
        sumY += y;
    }
    if (twiceArea != 0.0) {
        cx = sumX / (3.0 * twiceArea) + ax;
        cy = sumY / (3.0 * twiceArea) + ay;
        return;
    }
    cx = 0.0;
    cy = 0.0;
    if (polygon.ringCount() == 0) {
        return;
    }
    readRing(polygon, 0, points);
    for (const Point64& p : points) {
        cx += static_cast<double>(p.x - anchor.x);
        cy += static_cast<double>(p.y - anchor.y);
    }
    cx = cx / static_cast<double>(points.size()) + ax;
    cy = cy / static_cast<double>(points.size()) + ay;
}

} // namespace slideio::processor::detail
