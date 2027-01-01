// Requirements: UR-SPA-4
#pragma once

#include "pixel_runs.hpp"

#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>

namespace slideio::processor::detail {

/// The pixels of an object over its whole box.
struct Pixels {
    RowRuns runs;
    int64_t area = 0;
};
using PixelsPtr = std::shared_ptr<const Pixels>;

/// Scans an outline that is not empty.
/// @throws std::bad_alloc When memory is exhausted.
Pixels pixelsOf(const Polygon& outline);

/// The pixels of the objects asked for last, so that many objects over one large candidate do not
/// scan it once each. What is kept is bounded by its rows and runs together, not by the number of
/// objects: thousands of small candidates then leave a large one between them in place.
class PixelsCache {
public:
    /// @param budget The rows and runs that may be kept.
    explicit PixelsCache(size_t budget) : budget_(budget) {}

    /// The pixels of the object @p id, whose outline is @p outline. To make room, those not asked
    /// for the longest go first. An object that exceeds the budget by itself is scanned and not
    /// kept, and nothing goes for it.
    /// @throws std::bad_alloc When memory is exhausted.
    PixelsPtr pixelsFor(const ObjectId& id, const Polygon& outline);

    /// How many outlines were scanned.
    int64_t scans() const { return scans_; }

private:
    struct Entry {
        ObjectId id;
        PixelsPtr pixels;
        size_t size;  // its rows and runs
    };
    size_t budget_;
    size_t held_ = 0;        // the sum of the sizes, never above budget_
    std::list<Entry> kept_;  // the last asked for first
    std::map<ObjectId, std::list<Entry>::iterator> byId_;
    int64_t scans_ = 0;
};

} // namespace slideio::processor::detail
