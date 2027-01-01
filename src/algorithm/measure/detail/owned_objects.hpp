// Requirements: UR-SEG-14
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
// tile owns, which of them the halo rect cuts, and their pixels.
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

// The halo rect's pixels inside the level, in halo-local coordinates and empty
// when there are none, and which sides of the halo rect lie inside the level.
struct Visible {
    Rect64 pixels;
    bool leftInside;
    bool topInside;
    bool rightInside;
    bool bottomInside;
};

// An unknown level holds every pixel.
Visible visiblePixels(const OperationContext& context, const Rect64& halo);

// What the walk keeps of one owned object.
struct OwnedBase {
    bool truncated = false; // the halo rect cuts it
    Rect64 box{};           // of its seen pixels, halo-local
};

// The object of @p layer with the anchor @p packedAnchor.
ObjectId objectOf(LayerId layer, int64_t packedAnchor);

// What goes before a measurement name: nothing for an empty prefix, otherwise
// the prefix and one dot, which the prefix may already end in.
std::string namePrefix(std::string prefix);

// Enters into @p owned every object with a pixel in @p pixels whose anchor
// this tile holds and the run's restriction admits, and widens its box over
// its pixels there. An anchor on or beyond the level's right or bottom edge,
// which no tile holds, is judged at the level's last pixel; an unknown level
// moves none. Object derives from OwnedBase.
template <typename Object>
void collectOwned(const OperationContext& context, const BlockView& anchors, const Rect64& pixels,
                  std::unordered_map<int64_t, Object>& owned) {
    const Rect64 level = context.levelRectAtLevel();
    constexpr int64_t kUnbounded = std::numeric_limits<int64_t>::max();
    Point64 end{kUnbounded, kUnbounded};
    if (!level.isEmpty()) {
        end = context.toLevel0(Point64{level.right(), level.bottom()});
    }
    int64_t last = -1;
    Object* object = nullptr;
    for (int64_t y = pixels.y; y < pixels.bottom(); ++y) {
        const uint8_t* row = rowOf(anchors, 0, y);
        for (int64_t x = pixels.x; x < pixels.right(); ++x) {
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

// Calls visit(object, x, y) for each pixel of @p pixels an owned object holds,
// in row-major order.
template <typename Object, typename Visit>
void forEachOwned(const BlockView& anchors, const Rect64& pixels, std::unordered_map<int64_t, Object>& owned,
                  const Visit& visit) {
    int64_t last = -1;
    Object* object = nullptr;
    for (int64_t y = pixels.y; y < pixels.bottom(); ++y) {
        const uint8_t* row = rowOf(anchors, 0, y);
        for (int64_t x = pixels.x; x < pixels.right(); ++x) {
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

// Marks truncated each owned object with a pixel on a side of the halo rect
// that lies inside the level, and returns how many are.
template <typename Object>
int64_t markTruncated(const Visible& visible, const Rect64& halo, const BlockView& anchors,
                      std::unordered_map<int64_t, Object>& owned) {
    forEachOwned(anchors, visible.pixels, owned, [&](Object& object, int64_t x, int64_t y) {
        object.truncated = object.truncated || (visible.leftInside && x == 0) || (visible.topInside && y == 0) ||
                           (visible.rightInside && x == halo.width - 1) ||
                           (visible.bottomInside && y == halo.height - 1);
    });
    return static_cast<int64_t>(
        std::count_if(owned.begin(), owned.end(), [](const auto& entry) { return entry.second.truncated; }));
}

} // namespace slideio::processor::detail::owned

#endif
