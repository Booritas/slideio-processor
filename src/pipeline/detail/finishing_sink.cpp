// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-11
#include <pipeline/detail/finishing_sink.hpp>

#include <slideio/processor/core/object_record.hpp>

#include <algorithm>
#include <cassert>

namespace slideio::processor::detail {

FinishingSink::FinishingSink(ObjectSink& target, std::vector<std::pair<LayerId, const Operation*>> producers,
                             double pixelSizeMicrons, int32_t level, double levelScale,
                             std::atomic<int64_t>* droppedByFilter)
    : target_(target),
      producers_(std::move(producers)),
      context_{pixelSizeMicrons, level, levelScale},
      droppedByFilter_(droppedByFilter) {
    // A producer without a finishing step is treated as no producer: its
    // records pass on unchanged, uncopied and uncounted.
    for (std::pair<LayerId, const Operation*>& producer : producers_) {
        if (producer.second != nullptr && !producer.second->finishesObjects()) {
            producer.second = nullptr;
        }
    }
}

void FinishingSink::emit(const ObjectRecord& record) { emitKept(record); }

bool FinishingSink::emitKept(const ObjectRecord& record) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        const bool kept = target_.emitKept(record);
        if (kept) {
            ++emitted_;
        }
        return kept;
    }
    ObjectRecord finished(record);
    return finishAndPass(*producer, finished);
}

bool FinishingSink::emitOwned(ObjectRecord&& record) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        const bool kept = target_.emitOwned(std::move(record));
        if (kept) {
            ++emitted_;
        }
        return kept;
    }
    return finishAndPass(*producer, record);
}

bool FinishingSink::emitTagged(const ObjectRecord& record, int64_t provenance, int64_t joinKey) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        const bool kept = provenance == -1 ? target_.emitKept(record) : target_.emitTagged(record, provenance, joinKey);
        if (kept) {
            ++emitted_;
            trace(record.id(), provenance);
        }
        return kept;
    }
    ObjectRecord finished(record);
    return finishAndPass(*producer, finished, provenance, joinKey);
}

bool FinishingSink::emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        return pass(record, provenance, joinKey);
    }
    return finishAndPass(*producer, record, provenance, joinKey);
}

const Operation* FinishingSink::producerOf(LayerId layer) const {
    const auto producer = std::find_if(producers_.begin(), producers_.end(),
                                       [layer](const std::pair<LayerId, const Operation*>& p) {
                                           return p.first == layer;
                                       });
    return producer == producers_.end() ? nullptr : producer->second;
}

bool FinishingSink::finishAndPass(const Operation& producer, ObjectRecord& record, int64_t provenance,
                                  int64_t joinKey) {
#ifndef NDEBUG
    const LayerId layer = record.layer();
    const Point64 anchor = record.geometry().anchor();
#endif
    ObjectFinishContext context = context_;
    context.provenance = provenance;
    context.joinKey = joinKey;
    const bool kept = producer.finishObject(record, context);
    // Finishing must not move an object: its layer and anchor make its id.
    assert(record.layer() == layer);
    assert(record.geometry().anchor() == anchor);
    if (!kept) {
        if (droppedByFilter_ != nullptr) {
            ++*droppedByFilter_;
        }
        return false;
    }
    return pass(record, provenance, joinKey);
}

bool FinishingSink::pass(ObjectRecord& record, int64_t provenance, int64_t joinKey) {
    const ObjectId id = record.id();  // The target may move from the record.
    const bool kept = provenance == -1 ? target_.emitOwned(std::move(record))
                                       : target_.emitTaggedOwned(std::move(record), provenance, joinKey);
    if (kept) {
        ++emitted_;
        trace(id, provenance);
    }
    return kept;
}

void FinishingSink::traceProvenance(std::vector<std::pair<ObjectId, int64_t>>* buffer,
                                    std::vector<LayerId> layers) {
    std::lock_guard<std::mutex> lock(provenanceMutex_);
    provenanceBuffer_ = buffer;
    tracedLayers_ = std::move(layers);
}

void FinishingSink::trace(ObjectId id, int64_t provenance) {
    if (provenance == -1) {
        return;
    }
    std::lock_guard<std::mutex> lock(provenanceMutex_);
    if (provenanceBuffer_ == nullptr ||
        std::find(tracedLayers_.begin(), tracedLayers_.end(), id.layer()) == tracedLayers_.end()) {
        return;
    }
    provenanceBuffer_->emplace_back(id, provenance);
}

void FinishingSink::flush() { target_.flush(); }

int64_t FinishingSink::emittedCount() const { return emitted_.load(); }

} // namespace slideio::processor::detail
