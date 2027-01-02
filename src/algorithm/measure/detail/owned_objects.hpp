// Requirements: UR-SEG-14, UR-SEG-21
#ifndef SLIDEIO_PROCESSOR_ALGORITHM_MEASURE_DETAIL_OWNED_OBJECTS_HPP
#define SLIDEIO_PROCESSOR_ALGORITHM_MEASURE_DETAIL_OWNED_OBJECTS_HPP

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>

// The walk of one tile over the objects of an anchor raster, shared by the
// operations that measure under another layer's objects: which objects the
// tile owns, which of them the walked rect cuts, and their pixels. The view rect
// is what the anchor raster's view covers, the walk rect the part of it whose
// pixels are walked; both are at the level. An operation whose halo holds more
// than the objects' own margin walks less than the view.
namespace slideio::processor::detail::owned {

// Row @p y of plane @p plane of @p view.
const uint8_t* rowOf(const BlockView& view, int32_t plane, int64_t y);

// The raster bound under @p binding, checked to be one Int64 plane over the
// halo rect. The refusals start with @p operationName.
const BlockView& boundObjects(const OperationContext& context, const std::string& binding,
                              const char* operationName);

// Copies the tile of each plane of @p in, which covers @p halo, to @p out.
void passThrough(const BlockView& in, BlockView& out, const Rect64& tile, const Rect64& halo,
                 const char* operationName);

// The packed anchor at column @p x of the anchor raster row @p row.
int64_t anchorAt(const uint8_t* row, int64_t x);

// The walk rect's pixels inside the level, at the level and empty when there are
// none, and which sides of the walk rect lie inside the level.
struct Visible {
    Rect64 pixels;
    bool leftInside;
    bool topInside;
    bool rightInside;
    bool bottomInside;
};

// The view must hold the walk rect; pixels outside the view are not visible. An
// unknown level holds every pixel.
Visible visiblePixels(const OperationContext& context, const Rect64& viewRect, const Rect64& walkRect);

// What the walk keeps of one owned object.
struct OwnedBase {
    bool truncated = false; // the walk rect cuts it
    Rect64 box{};           // of its seen pixels, view-local
};

// The object of @p layer with the anchor @p packedAnchor.
ObjectId objectOf(LayerId layer, int64_t packedAnchor);

// What goes before a measurement name: nothing for an empty prefix, otherwise
// the prefix and one dot, which the prefix may already end in.
std::string namePrefix(std::string prefix);

// @p rect, at the level, in the coordinates of a view that covers @p viewRect.
inline Rect64 viewLocal(const Rect64& viewRect, const Rect64& rect) {
    return Rect64{rect.x - viewRect.x, rect.y - viewRect.y, rect.width, rect.height};
}

// Enters into @p owned every object with a pixel in @p pixels whose anchor
// this tile holds and the run's restriction admits, and widens its box over
// its pixels there. @p pixels is Visible::pixels, at the level and inside it;
// @p anchors covers @p viewRect, which holds them. An anchor on or beyond the
// level's right or bottom edge, which no tile holds, is judged at the level's
// last pixel; an unknown level moves none. Object derives from OwnedBase.
template <typename Object>
void collectOwned(const OperationContext& context, const BlockView& anchors, const Rect64& viewRect,
                  const Rect64& pixels, std::unordered_map<int64_t, Object>& owned) {
    const Rect64 walked = viewLocal(viewRect, pixels);
    const Rect64 level = context.levelRectAtLevel();
    constexpr int64_t kUnbounded = std::numeric_limits<int64_t>::max();
    Point64 end{kUnbounded, kUnbounded};
    if (!level.isEmpty()) {
        end = context.toLevel0(Point64{level.right(), level.bottom()});
    }
    int64_t last = -1;
    Object* object = nullptr;
    for (int64_t y = walked.y; y < walked.bottom(); ++y) {
        const uint8_t* row = rowOf(anchors, 0, y);
        for (int64_t x = walked.x; x < walked.right(); ++x) {
            const int64_t anchor = anchorAt(row, x);
            if (anchor != last) {
                last = anchor;
                object = nullptr;
                // -1 is no object; the packing is ObjectId::anchorPacked()'s.
                if (anchor >= 0 &&
                    context.admitsAnchor(Point64{std::min(anchor & ((int64_t(1) << 31) - 1), end.x - 1),
                                                 std::min(anchor >> 31, end.y - 1)})) {
                    object = &owned.try_emplace(anchor).first->second;
                }
            }
            if (object == nullptr) {
                continue;
            }
            Rect64& box = object->box;
            if (box.isEmpty()) {
                box = Rect64{x, y, 1, 1};
                continue;
            }
            const int64_t right = std::max(box.right(), x + 1);
            const int64_t bottom = std::max(box.bottom(), y + 1);
            box.x = std::min(box.x, x);
            box.width = right - box.x;
            box.height = bottom - box.y;
        }
    }
}

// Calls visit(object, x, y), in view-local coordinates, for each pixel of
// @p pixels an owned object holds, in row-major order. The rects are as for
// collectOwned().
template <typename Object, typename Visit>
void forEachOwned(const BlockView& anchors, const Rect64& viewRect, const Rect64& pixels,
                  std::unordered_map<int64_t, Object>& owned, const Visit& visit) {
    const Rect64 walked = viewLocal(viewRect, pixels);
    int64_t last = -1;
    Object* object = nullptr;
    for (int64_t y = walked.y; y < walked.bottom(); ++y) {
        const uint8_t* row = rowOf(anchors, 0, y);
        for (int64_t x = walked.x; x < walked.right(); ++x) {
            const int64_t anchor = anchorAt(row, x);
            if (anchor != last) {
                last = anchor;
                const auto found = owned.find(anchor);
                object = found == owned.end() ? nullptr : &found->second;
            }
            if (object != nullptr) {
                visit(*object, x, y);
            }
        }
    }
}

// Marks truncated each owned object with a pixel on a side of the walk rect
// that lies inside the level, and returns how many are. @p walkRect is the
// whole walk rect, not clipped to the level, and the view must hold it;
// @p visible is visiblePixels() of the same two rects.
template <typename Object>
int64_t markTruncated(const Visible& visible, const Rect64& viewRect, const Rect64& walkRect,
                      const BlockView& anchors, std::unordered_map<int64_t, Object>& owned) {
    const Rect64 walk = viewLocal(viewRect, walkRect);
    forEachOwned(anchors, viewRect, visible.pixels, owned, [&](Object& object, int64_t x, int64_t y) {
        object.truncated = object.truncated || (visible.leftInside && x == walk.x) ||
                           (visible.topInside && y == walk.y) || (visible.rightInside && x == walk.right() - 1) ||
                           (visible.bottomInside && y == walk.bottom() - 1);
    });
    return static_cast<int64_t>(
        std::count_if(owned.begin(), owned.end(), [](const auto& entry) { return entry.second.truncated; }));
}

} // namespace slideio::processor::detail::owned

#endif
