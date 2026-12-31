// Requirements: UR-EXT-3, UR-IMG-5, UR-ALG-5, UR-EXE-1, UR-STG-3, UR-SEG-3, UR-SEG-11, UR-PIX-12
#include <pipeline/detail/tile_evaluator.hpp>

#include <pipeline/detail/chain_step.hpp>
#include <pipeline/detail/fragment_merge.hpp>
#include <core/detail/level_mapping.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/packed_anchor.hpp>
#include <pipeline/detail/plane_buffers.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_record.hpp>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace slideio::processor::detail {

namespace {

bool holds(const Rect64& r, Point64 p) {
    return p.x >= r.x && p.y >= r.y && p.x - r.x < r.width && p.y - r.y < r.height;
}

} // namespace

TileObjectFilter::TileObjectFilter(ObjectSink* target, const Rect64& tileRect, const RasterMask* mask,
                                   const RestrictionFilter* restriction, RunCounters& counters, bool admitAtTag)
    : target_(target),
      tileRect_(tileRect),
      mask_(mask),
      restriction_(restriction),
      counters_(counters),
      admitAtTag_(admitAtTag) {}

void TileObjectFilter::emit(const ObjectRecord& record) { emitKept(record); }

bool TileObjectFilter::emitKept(const ObjectRecord& record) {
    if (!admits(record)) {
        return false;
    }
    if (ringsAreNormalised(record.geometry())) {
        return passed(target_->emitKept(record));
    }
    ObjectRecord normalised(record);
    normalise(normalised);
    return passed(target_->emitOwned(std::move(normalised)));
}

bool TileObjectFilter::emitOwned(ObjectRecord&& record) {
    if (!admits(record)) {
        return false;
    }
    if (!ringsAreNormalised(record.geometry())) {
        normalise(record);
    }
    return passed(target_->emitOwned(std::move(record)));
}

bool TileObjectFilter::emitTagged(const ObjectRecord& record, int64_t provenance, int64_t joinKey) {
    return passTagged(record, ProvenanceTags(provenance), joinKey);
}

bool TileObjectFilter::emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) {
    return passTaggedOwned(std::move(record), ProvenanceTags(provenance), joinKey);
}

bool TileObjectFilter::emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t provenanceCount,
                                  int64_t joinKey) {
    return passTagged(record, ProvenanceTags(provenance, provenanceCount), joinKey);
}

bool TileObjectFilter::emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t provenanceCount,
                                       int64_t joinKey) {
    return passTaggedOwned(std::move(record), ProvenanceTags(provenance, provenanceCount), joinKey);
}

bool TileObjectFilter::passTagged(const ObjectRecord& record, const ProvenanceTags& tags, int64_t joinKey) {
    if (!admitsTagged(record, tags)) {
        return false;
    }
    if (ringsAreNormalised(record.geometry())) {
        return passed(target_->emitTagged(record, tags.data(), tags.count(), joinKey));
    }
    ObjectRecord normalised(record);
    normalise(normalised);
    return passed(target_->emitTagged(normalised, tags.data(), tags.count(), joinKey));
}

bool TileObjectFilter::passTaggedOwned(ObjectRecord&& record, const ProvenanceTags& tags, int64_t joinKey) {
    if (!admitsTagged(record, tags)) {
        return false;
    }
    if (!ringsAreNormalised(record.geometry())) {
        normalise(record);
    }
    return passed(target_->emitTaggedOwned(std::move(record), tags.data(), tags.count(), joinKey));
}

bool TileObjectFilter::admits(const ObjectRecord& record) { return admitsPoint(record.geometry().anchor()); }

bool TileObjectFilter::admitsTagged(const ObjectRecord& record, const ProvenanceTags& tags) {
    if (!admitAtTag_ || tags.empty()) {
        return admits(record);
    }
    if (tags.count() > 1) {
        throw InternalError(("TileObjectFilter: a producer admitting at its tag emitted " +
                             std::to_string(tags.count()) + " tags")
                                .c_str());
    }
    return admitsPoint(unpackAnchor(tags.first()));
}

bool TileObjectFilter::admitsPoint(Point64 anchor) {
    if (!holds(tileRect_, anchor)) {
        ++counters_.droppedOutsideTile;
        return false;
    }
    // The ROI exactly in level 0, then the mask, which also sets the pixels straddling the ROI's edge.
    if ((restriction_ != nullptr && !restriction_->inRoi(anchor)) ||
        (mask_ != nullptr && !mask_->testLevel0(anchor))) {
        ++counters_.droppedByRestriction;
        return false;
    }
    return true;
}

void TileObjectFilter::normalise(ObjectRecord& record) {
    Polygon geometry = record.geometry();
    normaliseRings(geometry);
    record.setGeometry(geometry);
}

bool TileObjectFilter::passed(bool kept) {
    // Counted only when kept: the target's finishing step may discard it.
    if (kept) {
        ++emitted_;
    }
    return kept;
}

namespace {

template <typename T>
T& required(T* binding, const char* what) {
    if (binding == nullptr) {
        throw InvalidArgumentError((std::string("TileEvaluator: the ") + what + " is null").c_str());
    }
    return *binding;
}

} // namespace

TileEvaluator::TileEvaluator(const RunPlan& plan, std::vector<OperationPtr> operations, const SceneReader& reader,
                             Bindings bindings)
    : plan_(plan),
      operations_(std::move(operations)),
      reader_(reader),
      bindings_(std::move(bindings)),
      restriction_(plan, required(bindings_.spec, "spec"), required(bindings_.selector, "level selector"),
                   bindings_.maskSource, bindings_.memoryBudget) {
    required(bindings_.counters, "run counters");
    if (operations_.size() != plan_.operations.size() ||
        std::any_of(operations_.begin(), operations_.end(), [](const OperationPtr& op) { return !op; })) {
        throw InvalidArgumentError("TileEvaluator: the operations do not match the plan's chain");
    }
}

const RestrictionFilter& TileEvaluator::restriction() const noexcept { return restriction_; }

TileOutcome TileEvaluator::evaluate(int64_t tileIndex, const CancellationToken& token,
                                    const char** runningOperation, const Accumulation* accumulation,
                                    EvaluationMode mode) const {
    if (runningOperation != nullptr) {
        *runningOperation = nullptr;
    }
    const std::vector<OperationPtr>& operations = operations_;
    if (accumulation != nullptr &&
        (accumulation->position >= operations.size() || accumulation->accumulator == nullptr)) {
        throw InvalidArgumentError("TileEvaluator::evaluate: the accumulation names no operation");
    }
    const bool onDemand = mode == EvaluationMode::OnDemand;
    if (onDemand && accumulation != nullptr) {
        throw InvalidArgumentError("TileEvaluator::evaluate: an accumulation pass evaluates no tile on demand");
    }
    token.throwIfCancelled();
    const TileGrid& grid = plan_.grid;
    const Rect64 tile = grid.tileRectAtLevel(tileIndex);
    int64_t bytes = 0;

    // A tile outside the region is skipped without a mask: it is empty there anyway.
    if (!onDemand && restriction_.outsideRegion(tileIndex)) {
        if (accumulation == nullptr) {
            ++bindings_.counters->tilesSkipped;  // Once per run: the final pass counts it.
        }
        return TileOutcome{true, 0};
    }

    // The mask comes first: an excluded tile reads no pixel.
    const RasterMask mask = restriction_.buildTileMask(tileIndex);
    if (!mask.isNull()) {
        bytes += mask.regionAtLevel().width * mask.regionAtLevel().height;
    }
    // A tile evaluated on demand was skipped, and counted, by the pass.
    if (onDemand) {
        ++bindings_.counters->tilesEvaluatedOnDemand;
    } else if (restriction_.skips(mask, tileIndex)) {
        if (accumulation == nullptr) {
            ++bindings_.counters->tilesSkipped;  // Once per run: the final pass counts it.
        }
        return TileOutcome{true, bytes};
    }
    const RasterMask* tileMask = mask.isNull() ? nullptr : &mask;

    // The chain runs up to its end, or up to and including the accumulating operation,
    // which accumulates instead of applying; `end` is one past it.
    const bool finalPass = accumulation == nullptr;
    const size_t end = finalPass ? operations.size() : accumulation->position + 1;

    // The final pass applies over the whole tile, so a tile straddling the region's edge
    // meets the tiles beyond it at real seams. An accumulation pass applies over the part
    // inside the region: mask() is advisory, and an accumulator ignoring it then still
    // sees the region's pixels alone.
    const Rect64 applied = finalPass ? tile : tile.intersected(plan_.region);
    if (applied.isEmpty()) {
        return TileOutcome{true, bytes};
    }

    // Operation k writes `applied` grown by the halos of the operations after it, up to `end`.
    std::vector<Rect64> outputRects(end);
    Rect64 sourceRect = applied;
    for (size_t k = end; k-- > 0;) {
        outputRects[k] = sourceRect;
        sourceRect = growByHalo(sourceRect, operations[k]->halo());
    }

    // The samples as read stay alive for the whole chain: each operation sees them
    // over its own input rect as sourceInput(). The reservation counts every step's
    // buffers at once, so keeping them stays within it.
    PlaneBuffers source(sourceRect.width, sourceRect.height, plan_.planeTypes[0], plan_.channels);
    bytes += source.bytes();
    // A chain whose first operation reads no scene input keeps the zeros the buffers start with.
    if (plan_.readsSceneInput) {
        reader_.read(plan_.level, sourceRect, plan_.channels, source);
    }
    std::optional<PlaneBuffers> transformed;
    PlaneBuffers* current = &source;
    Rect64 currentRect = sourceRect;

    // Auxiliary rasters are filled once per tile over the first operation's halo rect,
    // the largest rect of the chain, which holds every later operation's input rect.
    std::vector<PlaneBuffers> auxiliaryBuffers;
    auxiliaryBuffers.reserve(bindings_.auxiliaries.size());
    for (const auto& auxiliary : bindings_.auxiliaries) {
        std::vector<int32_t> channels;
        for (int32_t c = 0; c < std::max<int32_t>(auxiliary.second->planeCount(), 0); ++c) {
            channels.push_back(c);
        }
        auxiliaryBuffers.emplace_back(sourceRect.width, sourceRect.height,
                                      std::vector<DataType>(channels.size(), auxiliary.second->planeType()),
                                      channels);
        bytes += auxiliaryBuffers.back().bytes();
        BlockView whole = auxiliaryBuffers.back().view(plan_.level, sourceRect, plan_.levelScale);
        auxiliary.second->fillTile(whole);
    }

    // An accumulation pass writes no sink: what the operations before the
    // accumulating one emit is dropped, seam fragments included.
    const SeamFragmentCallback dropFragment = [](const Polygon&, LayerId, const IntensityPartial*, int32_t,
                                                 int64_t, int64_t, const ProvenanceTags&, bool) {};

    for (size_t k = 0; k < end; ++k) {
        token.throwIfCancelled();
        Operation& op = *operations[k];
        const bool accumulates = !finalPass && k + 1 == end;
        const Rect64& outputRect = outputRects[k];
        const BlockView inputView = current->view(plan_.level, currentRect, plan_.levelScale);
        const BlockView sourceView = subView(source, sourceRect, currentRect, plan_.level, plan_.levelScale);
        // An accumulating operation writes nothing, so it gets no output buffer.
        std::optional<PlaneBuffers> output;
        BlockView outputView;
        if (!accumulates) {
            const std::vector<DataType>& outputTypes = plan_.planeTypes[k + 1];
            output.emplace(outputRect.width, outputRect.height, outputTypes,
                           outputChannels(*current, outputTypes.size()));
            bytes += output->bytes();
            outputView = output->view(plan_.level, outputRect, plan_.levelScale);
        }

        // Each operation sees the auxiliaries over its own input rect: a sub-view of
        // the buffers filled once, over the first operation's halo rect.
        std::vector<BlockView> auxiliaryViews;
        auxiliaryViews.reserve(auxiliaryBuffers.size());
        for (PlaneBuffers& buffers : auxiliaryBuffers) {
            auxiliaryViews.push_back(subView(buffers, sourceRect, currentRect, plan_.level, plan_.levelScale));
        }

        // A producer's objects pass the tile's filter, which admits at the tag
        // when that producer does (RunPlan::admitAtTag): one filter per producer.
        std::optional<TileObjectFilter> objects;
        if (finalPass && op.producesObjects() && bindings_.objectSink != nullptr) {
            objects.emplace(bindings_.objectSink, grid.tileRect(tileIndex), tileMask,
                            restriction_.restricted() ? &restriction_ : nullptr, *bindings_.counters,
                            static_cast<bool>(plan_.admitAtTag[k]));
        }
        OperationContextState state;
        if (finalPass) {
            state.objectSink = objects ? &*objects : nullptr;
            state.edgeSink = bindings_.edgeSink;
            state.annotationSink = bindings_.annotationSink;
            state.seamFragment = bindings_.seamFragment;
            state.truncatedCounter = &bindings_.counters->truncatedObjects;
            state.droppedCounter = &bindings_.counters->droppedPixels;
            state.removedCounter = &bindings_.counters->removedObjects;
            state.keptWholeCounter = &bindings_.counters->keptWholeObjects;
            state.oversizeCounter = &bindings_.counters->oversizeObjects;
            state.mergedCounter = &bindings_.counters->mergedObjects;
        } else {
            state.seamFragment = dropFragment;
        }
        for (size_t a = 0; a < bindings_.auxiliaries.size(); ++a) {
            state.auxiliaries.emplace_back(bindings_.auxiliaries[a].first, &auxiliaryViews[a]);
        }
        state.auxiliaryLayers = &plan_.auxiliaryLayers;
        state.sourceInput = &sourceView;
        state.targetLayer = plan_.targetLayers[k];
        state.level = plan_.level;
        state.tileRectAtLevel = outputRect;
        state.haloRectAtLevel = currentRect;
        state.levelRectAtLevel = plan_.levelRect;
        state.tileRect = rectToLevel0(outputRect, plan_.levelScale);
        state.haloRect = rectToLevel0(currentRect, plan_.levelScale);
        state.levelScale = plan_.levelScale;
        state.pixelSizeMicrons = bindings_.pixelSizeMicrons;
        state.channels = &bindings_.spec->channels();
        state.cancellation = &token;
        state.mask = tileMask;
        state.restriction = restriction_.restricted() ? &restriction_ : nullptr;
        state.admitAtTag = plan_.admitAtTag[k];
        state.tileIndex = tileIndex;

        // The operation's declarations decide the call shape; when it accumulates,
        // the call goes to the accumulator, a fresh instance of the same operation.
        const auto call = [&](OperationContext& context) {
            if (accumulates) {
                accumulation->accumulator->accumulate(context);
            } else {
                op.apply(context);
            }
        };
        if (runningOperation != nullptr) {
            *runningOperation = op.name();
        }
        applyStep(op.arity(), std::move(state), inputView, accumulates ? nullptr : &outputView, call);
        if (runningOperation != nullptr) {
            *runningOperation = nullptr;
        }
        if (accumulates) {
            return TileOutcome{false, bytes};
        }

        if (k + 1 < end) {
            zeroOutside(*output, outputRect, plan_.levelRect);
        }
        transformed = std::move(output);
        current = &*transformed;
        currentRect = outputRect;
    }

    // The raster holds the region alone: a tile writes its part inside the region, and
    // nothing when it has none. A tile evaluated on demand writes no raster tile: the
    // raster stays what the restriction selects.
    const Rect64 written = tile.intersected(plan_.region);
    if (bindings_.rasterSink != nullptr && !onDemand && !written.isEmpty()) {
        const BlockView result = subView(*current, currentRect, written, plan_.level, plan_.levelScale);
        bindings_.rasterSink->writeTile(result);
    }
    return TileOutcome{false, bytes};
}

} // namespace slideio::processor::detail
