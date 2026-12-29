// Requirements: UR-SEG-8, UR-SEG-15
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// For each k in [distance, count - distance), passes to put(k, first) the
/// pixel among item(k - distance) .. item(k + distance) that comes first under
/// @p precedes, or -1 when all are -1. item(k) is a pixel index, or -1 for none;
/// precedes(a, b) says whether pixel a comes before pixel b and must be a strict
/// total order. The candidates still able to come first are kept in
/// @p positions, which holds at least @p count entries, in order, so each item
/// is pushed and dropped once: O(count), whatever the distance.
template <typename Precedes, typename Item, typename Put>
void slidingFirst(int64_t count, int64_t distance, std::vector<int32_t>& positions, Precedes precedes, Item item,
                  Put put) {
    size_t head = 0;
    size_t tail = 0;
    // The window holds positions k, not pixels: their items are read back.
    for (int64_t k = 0; k < count; ++k) {
        const int32_t candidate = item(k);
        if (candidate >= 0) {
            while (tail > head && precedes(candidate, item(positions[tail - 1]))) {
                --tail;
            }
            positions[tail++] = static_cast<int32_t>(k);
        }
        if (k >= 2 * distance) {
            const int64_t centre = k - distance;
            while (tail > head && positions[head] < centre - distance) {
                ++head;
            }
            put(centre, tail > head ? item(positions[head]) : -1);
        }
    }
}

} // namespace slideio::processor::detail
