// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-11, UR-SEG-18
#pragma once

#include <pipeline/detail/provenance_tags.hpp>

#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

/// The run's object sink as every object reaches it: a record is handed to the
/// finishObject() of the operation producing its layer, then passed on to the
/// target unless that discards it. The tile filter and the seam merger both
/// emit into it, so an object found whole in one tile and one merged from seam
/// fragments are finished by one rule. A record on a layer no producer is
/// listed for passes unchanged, as does one whose producer's finishesObjects()
/// is false (read once, when the sink is built), and flush() is passed on to
/// the target.
/// A record is passed on with the target's emitOwned(), so it is copied at most
/// once here, and one arriving through emitOwned() or emitTaggedOwned() is not
/// copied at all. A record arriving tagged hands its tags and join key to
/// finishObject() in the ObjectFinishContext, and when it has a tag it is
/// passed on with the target's list form of emitTaggedOwned() instead; every
/// other record reaches finishObject() with provenance -1 and join key 0.
/// Once traceProvenance() is given a buffer, every record the target keeps
/// on a traced layer adds one (id, tag) pair per tag to that buffer, under the
/// sink's own mutex.
/// emit() may be called concurrently, as far as the target and the producers
/// allow.
class FinishingSink : public ObjectSink {
public:
    /// `producers` pairs each layer with the one operation producing it; both the
    /// target and the operations are borrowed and must outlive the sink.
    /// `levelScale` is the analysis level's scale, level-0 pixels per level pixel.
    /// `droppedByFilter`, when not null, counts the discarded records.
    FinishingSink(ObjectSink& target, std::vector<std::pair<LayerId, const Operation*>> producers,
                  double pixelSizeMicrons, int32_t level, double levelScale,
                  std::atomic<int64_t>* droppedByFilter = nullptr);

    /// As emitKept().
    void emit(const ObjectRecord& record) override;
    /// Finishes a copy of `record` and passes the copy on, with the target's
    /// emitOwned(), unless discarded; true when the target kept it.
    /// Throws what the producer's finishObject() or the target throws.
    bool emitKept(const ObjectRecord& record) override;
    /// As emitKept(), finishing @p record itself rather than a copy of it.
    bool emitOwned(ObjectRecord&& record) override;
    /// As emitKept(), with @p provenance and @p joinKey in the finishing
    /// context; a record whose provenance is not -1 is passed on with the
    /// target's emitTaggedOwned(). As the list form with that one tag.
    bool emitTagged(const ObjectRecord& record, int64_t provenance, int64_t joinKey) override;
    /// As emitTagged(), finishing @p record itself rather than a copy of it.
    bool emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) override;
    /// As emitTagged(), for a list of tags: the producer's finishObject() sees
    /// all of them and each is traced. UR-SEG-11, UR-SEG-18.
    bool emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t provenanceCount,
                    int64_t joinKey) override;
    /// As the list form of emitTagged(), finishing @p record itself rather
    /// than a copy of it.
    bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t provenanceCount,
                         int64_t joinKey) override;
    void flush() override;
    /// The records the target kept.
    int64_t emittedCount() const override;

    /// From now on, records the target keeps on one of @p layers add one
    /// (ObjectRecord::id(), tag) pair per tag to @p buffer. @p buffer is
    /// borrowed and must outlive the sink; null stops the buffering. Not to be
    /// called while records are being emitted.
    void traceProvenance(std::vector<std::pair<ObjectId, int64_t>>* buffer, std::vector<LayerId> layers);

private:
    // The operation producing @p layer, or null when none is listed.
    const Operation* producerOf(LayerId layer) const;
    // The two forms of emitTagged(), on a normalised list.
    bool finishTagged(const ObjectRecord& record, const ProvenanceTags& tags, int64_t joinKey);
    bool finishTaggedOwned(ObjectRecord&& record, const ProvenanceTags& tags, int64_t joinKey);
    // Finishes @p record with @p producer, given @p tags and @p joinKey, and
    // hands it to the target unless discarded; true when the target kept it.
    bool finishAndPass(const Operation& producer, ObjectRecord& record,
                       const ProvenanceTags& tags = ProvenanceTags(), int64_t joinKey = 0);
    // Hands the finished @p record to the target, owned, tagged when @p tags is
    // not empty, and counts it when kept.
    bool pass(ObjectRecord& record, const ProvenanceTags& tags, int64_t joinKey);
    // Buffers (@p id, tag) for each of @p tags when the layer of @p id is traced.
    void trace(ObjectId id, const ProvenanceTags& tags);

    ObjectSink& target_;
    std::vector<std::pair<LayerId, const Operation*>> producers_;
    ObjectFinishContext context_;
    std::atomic<int64_t>* droppedByFilter_;
    std::atomic<int64_t> emitted_{0};
    std::vector<std::pair<ObjectId, int64_t>>* provenanceBuffer_ = nullptr;  ///< Guarded by provenanceMutex_.
    std::vector<LayerId> tracedLayers_;
    std::mutex provenanceMutex_;
};

} // namespace slideio::processor::detail
