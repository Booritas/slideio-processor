// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-11, UR-SEG-18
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
    return finishTagged(record, ProvenanceTags(provenance), joinKey);
}

bool FinishingSink::emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) {
    return finishTaggedOwned(std::move(record), ProvenanceTags(provenance), joinKey);
}

bool FinishingSink::emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t provenanceCount,
                               int64_t joinKey) {
    return finishTagged(record, ProvenanceTags(provenance, provenanceCount), joinKey);
}

bool FinishingSink::emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t provenanceCount,
                                    int64_t joinKey) {
    return finishTaggedOwned(std::move(record), ProvenanceTags(provenance, provenanceCount), joinKey);
}

bool FinishingSink::finishTagged(const ObjectRecord& record, const ProvenanceTags& tags, int64_t joinKey) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        const bool kept = tags.empty() ? target_.emitKept(record)
                                       : target_.emitTagged(record, tags.data(), tags.count(), joinKey);
        if (kept) {
            ++emitted_;
            trace(record.id(), tags);
        }
        return kept;
    }
    ObjectRecord finished(record);
    return finishAndPass(*producer, finished, tags, joinKey);
}

bool FinishingSink::finishTaggedOwned(ObjectRecord&& record, const ProvenanceTags& tags, int64_t joinKey) {
    const Operation* producer = producerOf(record.layer());
    if (producer == nullptr) {
        return pass(record, tags, joinKey);
    }
    return finishAndPass(*producer, record, tags, joinKey);
}

const Operation* FinishingSink::producerOf(LayerId layer) const {
    const auto producer = std::find_if(producers_.begin(), producers_.end(),
                                       [layer](const std::pair<LayerId, const Operation*>& p) {
                                           return p.first == layer;
                                       });
    return producer == producers_.end() ? nullptr : producer->second;
}

bool FinishingSink::finishAndPass(const Operation& producer, ObjectRecord& record, const ProvenanceTags& tags,
                                  int64_t joinKey) {
#ifndef NDEBUG
    const LayerId layer = record.layer();
    const Point64 anchor = record.geometry().anchor();
#endif
    ObjectFinishContext context = context_;
    context.provenance = tags.first();
    context.joinKey = joinKey;
    context.provenanceTags = tags.data();
    context.provenanceTagCount = tags.count();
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
    return pass(record, tags, joinKey);
}

bool FinishingSink::pass(ObjectRecord& record, const ProvenanceTags& tags, int64_t joinKey) {
    const ObjectId id = record.id();  // The target may move from the record.
    const bool kept = tags.empty()
                          ? target_.emitOwned(std::move(record))
                          : target_.emitTaggedOwned(std::move(record), tags.data(), tags.count(), joinKey);
    if (kept) {
        ++emitted_;
        trace(id, tags);
    }
    return kept;
}

void FinishingSink::traceProvenance(std::vector<std::pair<ObjectId, int64_t>>* buffer,
                                    std::vector<LayerId> layers) {
    std::lock_guard<std::mutex> lock(provenanceMutex_);
    provenanceBuffer_ = buffer;
    tracedLayers_ = std::move(layers);
}

void FinishingSink::trace(ObjectId id, const ProvenanceTags& tags) {
    if (tags.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(provenanceMutex_);
    if (provenanceBuffer_ == nullptr ||
        std::find(tracedLayers_.begin(), tracedLayers_.end(), id.layer()) == tracedLayers_.end()) {
        return;
    }
    for (int32_t i = 0; i < tags.count(); ++i) {
        provenanceBuffer_->emplace_back(id, tags.data()[i]);
    }
}

void FinishingSink::flush() { target_.flush(); }

int64_t FinishingSink::emittedCount() const { return emitted_.load(); }

} // namespace slideio::processor::detail
