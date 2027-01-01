// Requirements: UR-SPA-4
#include "pixels_cache.hpp"

#include <utility>
#include <vector>

namespace slideio::processor::detail {

Pixels pixelsOf(const Polygon& outline) {
    Pixels pixels;
    pixels.runs = membershipRuns(outline, outline.boundingBox());
    pixels.area = runsArea(pixels.runs);
    return pixels;
}

PixelsPtr PixelsCache::pixelsFor(const ObjectId& id, const Polygon& outline) {
    const auto at = byId_.find(id);
    if (at != byId_.end()) {
        kept_.splice(kept_.begin(), kept_, at->second);
        return at->second->pixels;
    }
    ++scans_;
    PixelsPtr pixels = std::make_shared<const Pixels>(pixelsOf(outline));
    size_t size = pixels->runs.rows.size();
    for (const std::vector<PixelRun>& row : pixels->runs.rows) size += row.size();
    if (size > budget_) return pixels;
    // Compared this way round no sum can wrap; the loop ends, for with nothing kept held_ is 0.
    while (held_ > budget_ - size) {
        held_ -= kept_.back().size;
        byId_.erase(kept_.back().id);
        kept_.pop_back();
    }
    kept_.push_front(Entry{id, pixels, size});
    byId_.emplace(id, kept_.begin());
    held_ += size;
    return pixels;
}

} // namespace slideio::processor::detail
