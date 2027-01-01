// Requirements: UR-SEG-18
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

// The grouping kernel of segment.refine_objects' object merging (design
// 2026-12-31-object-merging §4). Everything is in the pixels of one context,
// the "map". Every answer is made from exact distances, anchors and row-major
// pixel order alone, so two tiles that both see what a question depends on
// answer it alike; where a map does not hold what is needed, the answer is
// "beyond", never a guess.

/// The raw objects of one context as the kernel reads them.
struct ObjectMap {
    /// width x height entries, row-major: an object's index, -1 for background.
    const int32_t* objectAt;
    int64_t width;
    int64_t height;
    /// Per object index, the object's raw anchor; no two are equal.
    const int64_t* anchors;
    /// Whether the pixel (x, y), in map coordinates and possibly outside the
    /// map, lies inside the level, a rectangle. A pixel outside the map but
    /// inside the level is "beyond": what it holds is unknown. A pixel outside
    /// the level holds no object and is never part of a bridge.
    std::function<bool(int64_t x, int64_t y)> insideLevel;
};

/// The closest pixels of two objects, and the gap between the objects.
struct NearestPair {
    Point64 a;   ///< In the member with the smaller anchor.
    Point64 b;   ///< In the other member.
    int64_t gap; ///< |dx| + |dy| - 1: the background pixels a 4-connected path between them crosses.
};

/// The pair of pixels of objects @p x and @p y at the smallest Manhattan
/// distance, ties to the row-major first a, then the row-major first b. a lies
/// in the member with the smaller anchor, whichever argument names it.
/// @p boxX and @p boxY hold all pixels of the two objects and lie inside the
/// map; each object has at least one pixel. A caller asking only about gaps up
/// to some d may clip each box to within d + 1 pixels of the other: a pair at
/// such a gap is found as it is without clipping, and a wider gap still comes
/// out wider than d; an object left without a pixel in its clipped box gives the
/// widest gap, INT64_MAX. Takes time and 4 bytes per pixel of the smallest rectangle
/// holding both boxes.
NearestPair nearestPair(const ObjectMap& map, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY);

/// The 4-connected digital segment from @p a to @p b without its two ends:
/// Bresenham's, each diagonal step split into a horizontal step then a
/// vertical one. Holds |dx| + |dy| - 1 pixels in order from @p a; empty when
/// the two are 4-adjacent or equal. The segment from @p b to @p a may differ,
/// so callers pass a NearestPair's a and b in that order.
std::vector<Point64> fourConnectedPath(Point64 a, Point64 b);

/// Whether the map holds everything an answer depends on.
enum class Reach {
    Known, ///< It does.
    Beyond ///< Pixels of the level outside the map are needed.
};

/// The object nearest to @p p, a pixel of the map, by Euclidean distance
/// between pixel centres, over the pixels within Chebyshev distance @p radius
/// of it; ties to the smaller anchor; -1 when none is within the radius.
/// Sets @p reach to Beyond, and returns -1, when that square leaves the map
/// on a side where the level goes on; to Known otherwise.
int32_t nearestObjectTo(const ObjectMap& map, Point64 p, int64_t radius, Reach& reach);

/// What a pair's path runs over.
enum class PathVerdict {
    Open,       ///< Background nearest to the pair's own objects.
    Obstructed, ///< A pixel of an object, or background nearest to a third object.
    Beyond      ///< Not known: nothing seen obstructs, but the map ends too near a path pixel.
};

/// Whether the path between objects @p x and @p y, at merge distance @p d, is
/// unobstructed: Open when every pixel of @p path is background whose nearest
/// object within radius @p d + 1 is x or y, as for an empty path. A pixel
/// known to obstruct makes it Obstructed even when another is Beyond.
PathVerdict pathVerdict(const ObjectMap& map, const std::vector<Point64>& path, int32_t x, int32_t y,
                        int64_t d);

/// The continuity criterion. True when the path is empty. Otherwise true when
/// the minimum of @p plane0 over the path pixels is at least @p fraction times
/// the smaller of the two shoulder means; a non-finite plane value on the path
/// or a shoulder makes it false. A shoulder is the pixels of x, or of y,
/// within Chebyshev distance 2 of a path pixel. @p plane0 gives input plane 0
/// at a map pixel. Callers skip the test when the fraction is 0.
bool pathContinuous(const ObjectMap& map, const std::vector<Point64>& path, int32_t x, int32_t y,
                    const std::function<double(int64_t, int64_t)>& plane0, double fraction);

/// Marks the bridge of the related pair (@p x, @p y) with @p groupId, not 0,
/// in @p bridge (one entry per map pixel, 0 for none): the path, and the lens
/// pixels 4-connected to it or to x or y through lens or path pixels. The lens
/// is the background pixels whose nearest object is x or y and whose
/// Euclidean distances to x and to y add up to at most g + 1, g being the
/// distance between @p nearest's a and b; it is exact for merge distances up to
/// 2046, and beyond that its rim may differ by a pixel, identically at every
/// tiling. A pixel marked already stays as it is.
/// @p nearest is the pair's nearestPair(), at a gap from 1 to @p d, and
/// @p path the fourConnectedPath() between its ends, found Open. Returns
/// Beyond, marking nothing, when a pixel that may be in the lens lies outside
/// the map or has the map end within @p d + 1 of it, inside the level.
/// Allocates 12 bytes per pixel of the smallest rectangle holding both boxes,
/// grown by @p d + 2 on every side, besides the distance transforms' own rows;
/// then, 11 of them freed, a stack of at most one Point64 per bridge pixel.
Reach markBridge(const ObjectMap& map, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY,
                 const NearestPair& nearest, const std::vector<Point64>& path, int64_t d, int32_t groupId,
                 std::vector<int32_t>& bridge);

/// The groups the related pairs make of the @p candidates, transitively: per
/// object, the smallest object index of its group (its own when related to
/// none), or -1 for an object not in @p candidates. A pair with an object that
/// is no candidate relates nothing. Indices are from 0 to @p objectCount - 1.
std::vector<int32_t> groupsOf(int32_t objectCount, const std::vector<int32_t>& candidates,
                              const std::vector<std::pair<int32_t, int32_t>>& related);

} // namespace slideio::processor::detail
