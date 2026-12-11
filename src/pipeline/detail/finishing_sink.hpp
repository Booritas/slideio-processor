// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-11
#pragma once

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
/// copied at all. A record arriving tagged hands its provenance and join key to
/// finishObject() in the ObjectFinishContext, and when its provenance is not -1
/// it is passed on with the target's emitTaggedOwned() instead; every other
/// record reaches finishObject() with provenance -1 and join key 0.
/// Once traceProvenance() is given a buffer, every record the target keeps
/// on a traced layer with a provenance other than -1 adds its (id, provenance)
/// pair to that buffer, under the sink's own mutex.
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
    /// target's emitTaggedOwned().
    bool emitTagged(const ObjectRecord& record, int64_t provenance, int64_t joinKey) override;
    /// As emitTagged(), finishing @p record itself rather than a copy of it.
    bool emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) override;
    void flush() override;
    /// The records the target kept.
    int64_t emittedCount() const override;

    /// From now on, records the target keeps on one of @p layers whose
    /// provenance is not -1 add their (ObjectRecord::id(), provenance) pair to
    /// @p buffer. @p buffer is borrowed and must outlive the sink; null stops
    /// the buffering. Not to be called while records are being emitted.
    void traceProvenance(std::vector<std::pair<ObjectId, int64_t>>* buffer, std::vector<LayerId> layers);

private:
    // The operation producing @p layer, or null when none is listed.
    const Operation* producerOf(LayerId layer) const;
    // Finishes @p record with @p producer, given @p provenance and @p joinKey,
    // and hands it to the target unless discarded; true when the target kept it.
    bool finishAndPass(const Operation& producer, ObjectRecord& record, int64_t provenance = -1,
                       int64_t joinKey = 0);
    // Hands the finished @p record to the target, owned, tagged when
    // @p provenance is not -1, and counts it when kept.
    bool pass(ObjectRecord& record, int64_t provenance, int64_t joinKey);
    // Buffers (@p id, @p provenance) when @p provenance is not -1 and the
    // layer of @p id is traced.
    void trace(ObjectId id, int64_t provenance);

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
