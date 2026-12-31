// Requirements: UR-SPA-2
#pragma once

#include "polygon_distance.hpp"

#include <slideio/processor/core/geometry.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// The rings of a region under a uniform grid of cells over its bounding box, so that a
/// distance to them reads the segments near the query instead of all of them.
///
/// The cells are squares. Their side is the mean segment length rounded up, at least 1, doubled
/// until the grid has no more cells than the region has segments (or than 4). Each cell lists the
/// segments whose bounding boxes meet it. Without the doubling the grid of a large region
/// with short segments would grow with its area.
///
/// The index copies what it needs: the polygon may go. Concurrent queries are safe.
class RegionIndex {
public:
    /// @throws std::bad_alloc When memory is exhausted.
    explicit RegionIndex(const Polygon& region);

    /// The region's bounding box; {0, 0, 0, 0} when the region is empty.
    const Rect64& boundingBox() const { return box_; }
    /// The number of segments, over every ring.
    int64_t segmentCount() const { return static_cast<int64_t>(segments_.size()); }

    /// The smallest distance between any of the @p count segments at @p edges and any segment
    /// of the region. Infinity when there are none of either.
    double nearest(const OutlineEdge* edges, size_t count) const;

private:
    size_t columnOf(double x) const;
    size_t rowOf(double y) const;

    Rect64 box_;
    std::vector<OutlineEdge> segments_;
    double cellSize_ = 1.0;
    size_t columns_ = 0;
    size_t rows_ = 0;
    // The lists of all cells one after the other, row by row: the list of the cell
    // c = row * columns_ + column is listed_[starts_[c]] to listed_[starts_[c + 1]], the end
    // excluded.
    std::vector<size_t> starts_;
    std::vector<size_t> listed_;
};

/// The smallest distance between the outline of @p a and the rings of @p b, holes included, in
/// the polygons' units; 0 when they touch or cross. There is no containment test: a polygon
/// inside the region is as far as the nearest ring. Infinity when either is empty.
/// @throws std::bad_alloc When memory is exhausted.
double outlineDistance(const Polygon& a, const RegionIndex& b);

/// The smallest distance between the point (@p x, @p y) and the rings of @p b, holes included; 0 on
/// a ring. Infinity when the region is empty.
double pointDistance(double x, double y, const RegionIndex& b);

} // namespace slideio::processor::detail
