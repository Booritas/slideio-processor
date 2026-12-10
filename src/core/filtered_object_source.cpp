// Requirements: UR-SEG-11, UR-RES-2
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

namespace slideio::processor {

namespace {

class EmptyCursor final : public Cursor {
public:
    bool next() override { return false; }
    const ObjectRecord& current() const override { throw InvalidArgumentError("cursor: there is no current object"); }
    int64_t position() const override { return -1; }
    void close() override {}
};

// The inner source's objects as the fixed filter admits them: each tile query is merged
// into the filter's.
class FilteredObjectSource final : public ObjectSource {
public:
    FilteredObjectSource(ObjectSource& inner, const ObjectQuery& filter) : inner_(&inner), filter_(filter) {}

    CursorPtr query(const ObjectQuery& tile) override {
        ObjectQuery merged;
        if (!merge(tile, merged)) return std::make_shared<EmptyCursor>();
        return inner_->query(merged);
    }

    int64_t count(const ObjectQuery& tile) const override {
        ObjectQuery merged;
        return merge(tile, merged) ? inner_->count(merged) : 0;
    }

    bool get(ObjectId id, ObjectRecord& out) const override { return inner_->get(id, out); }

private:
    // Builds the filter's query with the tile's box intersected in. False when the two
    // boxes do not overlap, so no object can satisfy both.
    // Every filter is copied by name, so a filter added to ObjectQuery must be added here
    // too (object_query.hpp says so at its setters); limit() alone is left out on purpose.
    bool merge(const ObjectQuery& tile, ObjectQuery& out) const {
        out.layer(filter_.layerValue());
        if (filter_.hasStage()) out.stage(filter_.stageValue());
        if (filter_.hasWithinPolygon()) out.withinPolygon(filter_.withinPolygonValue(), filter_.withinPolygonPredicate());
        if (filter_.hasLabel()) out.label(filter_.labelValue());
        out.labelFilter(filter_.labelFilterValue());
        out.attachment(filter_.attachmentValue());
        for (int32_t i = 0; i < filter_.measurementBoundCount(); ++i) {
            const MeasurementBound bound = filter_.measurementBoundAt(i);
            if (bound.isLowerBound) {
                out.measurementAtLeast(bound.name, bound.value);
            } else {
                out.measurementAtMost(bound.name, bound.value);
            }
        }
        out.visibility(filter_.visibilityValue());
        if (!tile.hasIntersecting()) {
            if (filter_.hasIntersecting()) out.intersecting(filter_.intersectingValue());
            return true;
        }
        Rect64 box = tile.intersectingValue();
        if (filter_.hasIntersecting()) {
            const Rect64 own = filter_.intersectingValue();
            const int64_t x0 = std::max(box.x, own.x);
            const int64_t y0 = std::max(box.y, own.y);
            const int64_t x1 = std::min(box.x + box.width, own.x + own.width);
            const int64_t y1 = std::min(box.y + box.height, own.y + own.height);
            if (x1 <= x0 || y1 <= y0) return false;
            box = Rect64{x0, y0, x1 - x0, y1 - y0};
        }
        out.intersecting(box);
        return true;
    }

    ObjectSource* inner_;  // borrowed
    ObjectQuery filter_;
};

} // namespace

std::shared_ptr<ObjectSource> makeFilteredObjectSource(ObjectSource& inner, const ObjectQuery& filter) {
    if (!filter.hasLayer()) {
        throw InvalidArgumentError("makeFilteredObjectSource: the filter needs a layer");
    }
    if (filter.hasLimit()) {
        throw InvalidArgumentError("makeFilteredObjectSource: the filter must not carry a limit");
    }
    return std::make_shared<FilteredObjectSource>(inner, filter);
}

} // namespace slideio::processor
