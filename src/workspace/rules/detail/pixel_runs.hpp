// Requirements: UR-SPA-4
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// Pixels x0 to x1 of one row, x1 excluded, in absolute level-0 coordinates. Never empty.
struct PixelRun {
    int64_t x0, x1;
};

/// A set of pixels as runs, row by row: rows[i] holds the row y0 + i. The runs of a row are
/// sorted and disjoint, and no two of them touch. The memory goes with the runs and the rows,
/// not with the area.
struct RowRuns {
    int64_t y0 = 0;
    std::vector<std::vector<PixelRun>> rows;
};

/// The pixels of @p window whose centre lies inside @p polygon: those Polygon::contains()
/// accepts, so under the even-odd rule, and a centre on an edge belongs to the pixels on the
/// edge's right. There is one row for each row of the window, empty ones included, and none for
/// an empty window. The window's right() and bottom() must fit int64_t.
///
/// Unlike the coverage kernel of core (core/detail/coverage.hpp), a pixel that an edge only
/// passes through does not count, so polygons that share a diagonal side share no pixel.
/// @throws std::bad_alloc When memory is exhausted.
RowRuns membershipRuns(const Polygon& polygon, const Rect64& window);

/// The number of pixels.
int64_t runsArea(const RowRuns& runs);

/// The number of pixels in both sets. Their rows may differ.
int64_t intersectionArea(const RowRuns& a, const RowRuns& b);

/// Sets @p out to the pixels in both sets, over the rows of @p a. What @p out held goes, its
/// memory is used again. @p out must be neither @p a nor @p b.
/// @throws std::bad_alloc When memory is exhausted.
void intersectInto(const RowRuns& a, const RowRuns& b, RowRuns& out);

/// Adds the pixels of @p runs to @p accumulator, whose rows grow to cover those of @p runs, any
/// gap between the two included.
/// @throws std::bad_alloc When memory is exhausted.
void unionInto(RowRuns& accumulator, const RowRuns& runs);

} // namespace slideio::processor::detail
