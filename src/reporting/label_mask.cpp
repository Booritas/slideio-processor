// Requirements: UR-RES-7
#include <slideio/processor/reporting/label_mask.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/object_store.hpp>

#include <cstdint>
#include <memory>
#include <utility>

namespace slideio::processor {

namespace {

// Yields the inner cursor's records with each label replaced by the mask value.
class ValueCursor final : public Cursor {
public:
    ValueCursor(CursorPtr inner, const AnnotationStore& annotations, LabelId fixed)
        : inner_(std::move(inner)), annotations_(&annotations), fixed_(fixed) {}

    bool next() override {
        if (!inner_->next()) return false;
        record_ = inner_->current();
        if (fixed_.isValid()) {
            record_.setLabel(fixed_);
        } else if (annotations_->labelCount(record_.id()) > 0) {
            record_.setLabel(annotations_->labelAt(record_.id(), 0));
        } else {
            record_.clearLabel();
        }
        return true;
    }
    const ObjectRecord& current() const override { return record_; }
    int64_t position() const override { return inner_->position(); }
    void close() override { inner_->close(); }

private:
    CursorPtr inner_;
    const AnnotationStore* annotations_;
    LabelId fixed_;
    ObjectRecord record_;
};

// The store's objects as the query admits them: each tile query from core's rasteriser
// is merged into the caller's, and each record's label is the mask value.
class QueryObjects final : public ObjectSource {
public:
    QueryObjects(Store& store, const ObjectQuery& query)
        : store_(&store),
          filtered_(makeFilteredObjectSource(store.objects(), query)),
          fixed_(query.hasLabel() ? query.labelValue() : LabelId()) {}

    CursorPtr query(const ObjectQuery& tile) override {
        return std::make_shared<ValueCursor>(filtered_->query(tile), store_->annotations(), fixed_);
    }

    int64_t count(const ObjectQuery& tile) const override { return filtered_->count(tile); }

    bool get(ObjectId, ObjectRecord&) const override {
        throw InternalError("label mask source: get is not supported");
    }

private:
    Store* store_;  // borrowed
    std::shared_ptr<ObjectSource> filtered_;
    LabelId fixed_;
};

// core's Label source over QueryObjects, which it owns.
class LabelMaskSource final : public TileRasterSource {
public:
    LabelMaskSource(Store& store, const ObjectQuery& query)
        : objects_(store, query),
          source_(makeLayerRasterSource(objects_, query.layerValue(), LayerRasterContent::Label)) {}

    void fillTile(BlockView& out) override { source_->fillTile(out); }
    DataType planeType() const override { return source_->planeType(); }
    int32_t planeCount() const override { return source_->planeCount(); }

private:
    QueryObjects objects_;  // declared first: source_ borrows it
    TileRasterSourcePtr source_;
};

} // namespace

TileRasterSourcePtr makeLabelMaskSource(Store& store, const ObjectQuery& query) {
    if (!query.hasLayer() || !query.layerValue().isValid()) {
        throw InvalidArgumentError("makeLabelMaskSource: the query needs a layer");
    }
    return std::make_shared<LabelMaskSource>(store, query);
}

} // namespace slideio::processor
