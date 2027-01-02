// Requirements: UR-IMG-11, UR-ALG-3, UR-ALG-4, UR-EXE-1, UR-IMG-5, UR-STG-3, UR-SEG-3, UR-SEG-11, UR-SEG-14, UR-PIX-12
#include <pipeline/detail/run_plan.hpp>

#include <pipeline/detail/type_contract.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace slideio::processor::detail {

namespace {

constexpr int64_t kInt64Max = std::numeric_limits<int64_t>::max();
constexpr const char* kWhere = "Pipeline::validate: ";

[[noreturn]] void invalid(const std::string& message) {
    throw InvalidArgumentError((kWhere + message).c_str());
}

// As invalid(), for a refusal of one operation: ErrorContext::operationName names it, so
// a caller that wraps the error (StageRunner) can copy it.
[[noreturn]] void invalid(const char* operation, const std::string& message) {
    ErrorContext context;
    context.operationName = operation;
    throw InvalidArgumentError((kWhere + message).c_str(), context);
}

// Non-negative arithmetic that saturates at int64's maximum instead of
// overflowing: a saturated need is still above any ceiling.
int64_t addSat(int64_t a, int64_t b) noexcept { return a > kInt64Max - b ? kInt64Max : a + b; }
int64_t mulSat(int64_t a, int64_t b) noexcept {
    if (a == 0 || b == 0) {
        return 0;
    }
    return a > kInt64Max / b ? kInt64Max : a * b;
}

// Whether a `measurements` text (comma-separated MeasurementKind spellings) selects a kind measured
// from the scene's samples. PlaneMean is not one: it measures the chain's plane. Spelled out here
// because the kinds belong to the algorithm module, which this one does not depend on.
bool selectsSceneIntensity(const char* measurements) {
    const std::string list = "," + std::string(measurements) + ",";
    for (const char* kind : {",IntensityMean,", ",IntensityStdDev,", ",IntensityMin,", ",IntensityMax,",
                             ",IntensityIntegrated,"}) {
        if (list.find(kind) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// A chain whose first operation reads no scene input leaves sourceInput() all zeros, so a later
// operation measuring intensity from it would store zeros for a real channel. One that produces no
// objects (measure.intensity, measure.texture, measure.spots) measures the chain's planes, not the
// scene, and is exempt.
void checkNoSceneIntensity(const std::vector<OperationPtr>& operations) {
    if (operations.empty() || operations.front()->readsSceneInput()) {
        return;
    }
    for (size_t k = 1; k < operations.size(); ++k) {
        if (!operations[k]->producesObjects()) {
            continue;
        }
        const char* measurements = operations[k]->parameters().getString("measurements", nullptr);
        if (measurements != nullptr && selectsSceneIntensity(measurements)) {
            invalid(operations[k]->name(), "operation " + std::to_string(k + 1) + " '" + operations[k]->name() +
                    "' measures intensity from the scene, but the first operation '" + operations.front()->name() +
                    "' reads no scene input");
        }
    }
}

int64_t planeBytes(const std::vector<DataType>& types) {
    int64_t total = 0;
    for (DataType type : types) {
        total = addSat(total, dataTypeSizeBytes(type));
    }
    return total;
}

std::string bytesText(int64_t bytes) {
    return bytes == kInt64Max ? "more than " + std::to_string(kInt64Max) : std::to_string(bytes);
}

// (d) The selected scene channels, in plane order.
std::vector<int32_t> selectedChannels(const ChannelSelection& selection, int32_t channelCount) {
    std::vector<int32_t> channels;
    if (selection.isAll()) {
        for (int32_t c = 0; c < channelCount; ++c) {
            channels.push_back(c);
        }
        return channels;
    }
    if (selection.count() == 0) {
        invalid("the channel selection is empty");
    }
    for (int32_t i = 0; i < selection.count(); ++i) {
        const int32_t c = selection.at(i);
        if (c < 0 || c >= channelCount) {
            invalid("channel " + std::to_string(c) + " is out of range [0, " + std::to_string(channelCount) + ")");
        }
        channels.push_back(c);
    }
    return channels;
}

// (f) Scene rect, ROI and polygon bounding box, intersected in level-0 pixels.
Rect64 regionAtLevel0(const PipelineSpec& spec, const LevelDims& level0) {
    Rect64 region{0, 0, level0.width, level0.height};
    if (spec.hasRoi()) {
        region = region.intersected(spec.roi());
    }
    if (spec.hasPolygon() && !region.isEmpty()) {
        region = region.intersected(spec.polygon().boundingBox());
    }
    return region;
}

// The region at a level: the level-0 region mapped outward, clipped to the level.
// May be empty.
Rect64 regionAtLevel(const Rect64& region0, int32_t level, const LevelSelector& selector,
                     const std::vector<LevelDims>& levels) {
    const LevelDims& dims = levels[static_cast<size_t>(level)];
    return selector.mapToLevel(region0, level).intersected(Rect64{0, 0, dims.width, dims.height});
}

Rect64 requireRegion(const Rect64& region) {
    if (region.isEmpty()) {
        invalid("the restriction does not intersect the scene");
    }
    return region;
}

std::string planeLabel(size_t step, size_t plane, const std::vector<int32_t>& channels) {
    return step == 0 ? "channel " + std::to_string(channels[plane]) : "plane " + std::to_string(plane);
}

// (g) Walks the chain's plane types; returns them per step.
std::vector<std::vector<DataType>> walkTypes(const std::vector<OperationPtr>& operations,
                                             const std::vector<DataType>& sourceTypes,
                                             const std::vector<int32_t>& channels) {
    for (size_t plane = 0; plane < sourceTypes.size(); ++plane) {
        if (sourceTypes[plane] == DataType::Unknown) {
            const std::string message = std::string(kWhere) + "channel " + std::to_string(channels[plane]) +
                                        " has a type the pipeline cannot read";
            throw UnsupportedDataTypeError(message.c_str(), DataType::Unknown, DataTypeSet());
        }
    }
    std::vector<std::vector<DataType>> steps{sourceTypes};
    for (size_t k = 0; k < operations.size(); ++k) {
        const Operation& op = *operations[k];
        const std::vector<DataType>& in = steps.back();
        const DataTypeSet supported = op.supportedTypes();
        for (DataType type : in) {
            if (!operationAccepts(supported, type)) {
                const std::string message =
                    std::string(kWhere) + "the operation does not accept " + dataTypeName(type) + " input";
                ErrorContext context;
                context.operationName = op.name();
                throw UnsupportedDataTypeError(message.c_str(), type, supported, context);
            }
        }
        std::vector<DataType> out;
        if (op.arity() == ChannelArity::Joint) {
            if (op.requiresUniformTypes() &&
                std::any_of(in.begin(), in.end(), [&in](DataType t) { return t != in.front(); })) {
                std::string message =
                    std::string(kWhere) + "the operation requires one type across its planes but receives";
                for (size_t plane = 0; plane < in.size(); ++plane) {
                    message += (plane == 0 ? " " : ", ") + planeLabel(k, plane, channels) + " (" +
                               dataTypeName(in[plane]) + ")";
                }
                ErrorContext context;
                context.operationName = op.name();
                throw ChannelArityError(message.c_str(), static_cast<int32_t>(in.size()), context);
            }
            const int32_t count = op.outputPlaneCount(static_cast<int32_t>(in.size()));
            if (count < 1) {
                invalid(op.name(), "the operation declares " + std::to_string(count) + " output planes");
            }
            out.assign(static_cast<size_t>(count), op.outputType(in.front()));
        } else {
            for (DataType type : in) {
                out.push_back(op.outputType(type));
            }
        }
        for (DataType type : out) {
            if (dataTypeSizeBytes(type) <= 0) {
                invalid(op.name(), "the operation declares no output type for its input");
            }
        }
        steps.push_back(std::move(out));
    }
    return steps;
}

// (h) The layer each operation writes. A layer has at most one producer, which
// finishes every object stored in it.
std::vector<LayerId> resolveTargetLayers(const std::vector<OperationPtr>& operations, const PipelineSpec& spec,
                                         const std::vector<std::pair<std::string, LayerId>>& layers) {
    std::vector<LayerId> targets;
    for (size_t k = 0; k < operations.size(); ++k) {
        const Operation& op = *operations[k];
        if (!op.producesObjects()) {
            targets.emplace_back();
            continue;
        }
        const OperationParameters& parameters = spec.operationParameters(static_cast<int32_t>(k));
        // An empty name counts as absent (SDS 04 4.4), a non-string value is an error.
        bool present = false;
        for (int32_t i = 0; i < parameters.count(); ++i) {
            present = present || std::strcmp(parameters.keyAt(i), "targetLayer") == 0;
        }
        const std::pair<std::string, LayerId>* bound = nullptr;
        const char* name = present ? parameters.getString("targetLayer", nullptr) : nullptr;
        if (present && name == nullptr) {
            invalid(op.name(),
                    "the operation's \"targetLayer\" parameter is not a string");
        }
        if (name && *name) {
            const auto found = std::find_if(layers.begin(), layers.end(),
                                            [name](const std::pair<std::string, LayerId>& l) { return l.first == name; });
            if (found == layers.end()) {
                invalid(op.name(), std::string("the operation targets layer \"") + name + "\", which is not bound");
            }
            bound = &*found;
        } else if (layers.size() == 1) {
            bound = &layers.front();
        } else if (layers.empty()) {
            invalid(op.name(), "the operation has no target layer: no layer is bound");
        } else {
            invalid(op.name(),
                    "the operation has no target layer and " + std::to_string(layers.size()) +
                    " layers are bound; name one with its \"targetLayer\" parameter");
        }
        for (size_t earlier = 0; earlier < k; ++earlier) {
            if (operations[earlier]->producesObjects() && targets[earlier] == bound->second) {
                invalid(op.name(), std::string("the operation and operation ") + operations[earlier]->name() +
                        " both target layer \"" + bound->first + "\"");
            }
        }
        targets.push_back(bound->second);
    }
    return targets;
}

// The layer behind each producer's provenance binding: with an edge sink, a
// producer naming a binding and asserting an edge (not EmitEdge::NoEdge) needs
// it bound with a layer, which its tags' anchors lie on. Without a sink, or for
// a NoEdge producer, no edge is asserted, so an unbound binding resolves to no
// layer and the tags assert nothing.
std::vector<LayerId> resolveProvenanceLayers(const std::vector<OperationPtr>& operations,
                                             const std::vector<std::pair<std::string, LayerId>>& auxiliaryLayers,
                                             bool hasEdgeSink) {
    std::vector<LayerId> layers;
    for (const OperationPtr& op : operations) {
        const char* binding = op->producesObjects() ? op->provenanceBinding() : nullptr;
        if (binding == nullptr) {
            layers.emplace_back();
            continue;
        }
        const auto found = std::find_if(auxiliaryLayers.begin(), auxiliaryLayers.end(),
                                        [binding](const std::pair<std::string, LayerId>& a) {
                                            return a.first == binding;
                                        });
        if (found == auxiliaryLayers.end()) {
            // A NoEdge producer asserts nothing, so it needs no layer either.
            if (!hasEdgeSink || op->provenanceEdge() == EmitEdge::NoEdge) {
                layers.emplace_back();
                continue;
            }
            invalid(op->name(), std::string("the operation's provenance binding \"") + binding +
                                    "\" is not bound to an auxiliary raster with a layer");
        }
        layers.push_back(found->second);
    }
    return layers;
}

// The edge each operation's provenance tags assert: its provenanceEdge() when it
// produces objects, EmitEdge::DerivedFrom otherwise.
std::vector<EmitEdge> resolveProvenanceEdges(const std::vector<OperationPtr>& operations) {
    std::vector<EmitEdge> edges;
    edges.reserve(operations.size());
    for (const OperationPtr& op : operations) {
        edges.push_back(op->producesObjects() ? op->provenanceEdge() : EmitEdge::DerivedFrom);
    }
    return edges;
}

// Per operation: whether it names a provenance binding and asserts no
// derived-from edge with its tags, so they bind its objects for admission.
std::vector<bool> resolveAdmitAtTag(const std::vector<OperationPtr>& operations, const std::vector<EmitEdge>& edges) {
    std::vector<bool> admit;
    admit.reserve(operations.size());
    for (size_t k = 0; k < operations.size(); ++k) {
        admit.push_back(operations[k]->producesObjects() && operations[k]->provenanceBinding() != nullptr &&
                        edges[k] != EmitEdge::DerivedFrom);
    }
    return admit;
}

// An operation producing objects finds its seams on its own tile rect, which a
// later operation's halo would grow: no operation with a halo may follow it.
void checkNothingGrowsObjectTiles(const std::vector<OperationPtr>& operations) {
    for (size_t k = 0; k < operations.size(); ++k) {
        if (!operations[k]->producesObjects()) {
            continue;
        }
        for (size_t later = k + 1; later < operations.size(); ++later) {
            // A negative halo is refused on its own, by sumHalos.
            const Halo h = operations[later]->halo();
            if (h.left > 0 || h.top > 0 || h.right > 0 || h.bottom > 0) {
                invalid(operations[k]->name(), "the operation produces objects and must not be followed by a halo");
            }
        }
    }
}

// A per-channel operation runs once per plane: producing objects over several, it
// would emit each object once per plane into its one layer, under one id.
void checkPerChannelProducersGetOnePlane(const std::vector<OperationPtr>& operations,
                                         const std::vector<std::vector<DataType>>& planeTypes) {
    for (size_t k = 0; k < operations.size(); ++k) {
        const Operation& op = *operations[k];
        if (op.producesObjects() && op.arity() == ChannelArity::PerChannel && planeTypes[k].size() > 1) {
            invalid(op.name(),
                    "the operation produces objects and runs per channel, so it must be given exactly one channel");
        }
    }
}

Halo sumHalos(const std::vector<OperationPtr>& operations) {
    int64_t left = 0, top = 0, right = 0, bottom = 0;
    for (const OperationPtr& op : operations) {
        const Halo h = op->halo();
        if (h.left < 0 || h.top < 0 || h.right < 0 || h.bottom < 0) {
            invalid(op->name(), "the operation declares a negative halo");
        }
        left += h.left;
        top += h.top;
        right += h.right;
        bottom += h.bottom;
    }
    constexpr int64_t kMax = std::numeric_limits<int32_t>::max();
    if (left > kMax || top > kMax || right > kMax || bottom > kMax) {
        invalid("the chain's halo does not fit int32");
    }
    return Halo{static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<int32_t>(right),
                static_cast<int32_t>(bottom)};
}

} // namespace

bool selectsIntegratedIntensity(const Operation& operation) {
    const char* measurements = operation.parameters().getString("measurements", nullptr);
    return measurements != nullptr &&
           ("," + std::string(measurements) + ",").find(",IntensityIntegrated,") != std::string::npos;
}

RunPlan buildRunPlan(const RunPlanInputs& inputs) {
    const PipelineSpec& spec = *inputs.spec;
    const std::vector<LevelDims>& levels = *inputs.levels;
    const LevelSelector& selector = *inputs.selector;
    const OperationCatalog& catalog = OperationCatalog::instance();

    // (b) At least one operation; (c) every name registered.
    if (spec.operationCount() == 0) {
        invalid("the spec has no operation");
    }
    for (int32_t k = 0; k < spec.operationCount(); ++k) {
        if (catalog.isRule(spec.operationName(k))) {
            invalid(spec.operationName(k), "the name is an object rule, not an operation");
        }
        if (!catalog.isRegistered(spec.operationName(k))) {
            invalid(spec.operationName(k), "the operation is not registered");
        }
    }

    // (d) Channels; (e) an explicit level.
    const std::vector<DataType>& channelTypes = *inputs.channelTypes;
    const std::vector<int32_t> channels =
        selectedChannels(spec.channels(), static_cast<int32_t>(channelTypes.size()));
    const int32_t levelCount = static_cast<int32_t>(levels.size());
    if (spec.analysisLevel() >= levelCount) {
        invalid("analysis level " + std::to_string(spec.analysisLevel()) + " is out of range [0, " +
                std::to_string(levelCount) + ")");
    }

    // (f) The region.
    const Rect64 region0 = regionAtLevel0(spec, levels.front());
    if (region0.isEmpty()) {
        invalid("the restriction does not intersect the scene");
    }

    // (g) Types, on operations created from the spec.
    std::vector<OperationPtr> operations;
    for (int32_t k = 0; k < spec.operationCount(); ++k) {
        operations.push_back(catalog.create(spec.operationName(k), spec.operationParameters(k)));
    }
    std::vector<DataType> sourceTypes;
    for (int32_t c : channels) {
        sourceTypes.push_back(channelTypes[static_cast<size_t>(c)]);
    }
    std::vector<std::vector<DataType>> planeTypes = walkTypes(operations, sourceTypes, channels);
    checkNoSceneIntensity(operations);

    // (h) Target layers.
    std::vector<LayerId> targetLayers = resolveTargetLayers(operations, spec, *inputs.layers);
    checkNothingGrowsObjectTiles(operations);
    checkPerChannelProducersGetOnePlane(operations, planeTypes);
    std::vector<std::pair<std::string, LayerId>> auxiliaryLayers =
        inputs.auxiliaryLayers != nullptr ? *inputs.auxiliaryLayers : std::vector<std::pair<std::string, LayerId>>();
    std::vector<LayerId> provenanceLayers = resolveProvenanceLayers(operations, auxiliaryLayers, inputs.hasEdgeSink);
    std::vector<EmitEdge> provenanceEdges = resolveProvenanceEdges(operations);
    std::vector<bool> admitAtTag = resolveAdmitAtTag(operations, provenanceEdges);

    // Bound auxiliary rasters: each declares at least one plane of a type with a size.
    for (const auto& auxiliary : *inputs.auxiliaries) {
        if (auxiliary.second->planeCount() <= 0) {
            invalid("auxiliary raster \"" + auxiliary.first + "\" declares no plane");
        }
        if (dataTypeSizeBytes(auxiliary.second->planeType()) <= 0) {
            invalid("auxiliary raster \"" + auxiliary.first + "\" declares a plane type without a size");
        }
    }

    // (i) Whole-level layout, budget and level.
    const auto whole = std::find_if(operations.begin(), operations.end(), [](const OperationPtr& op) {
        return op->tileRequirement() == TileRequirement::WholeLevel;
    });
    const bool wholeLevel = whole != operations.end();
    int64_t bytesPerPixel = 0;
    for (const std::vector<DataType>& step : planeTypes) {
        bytesPerPixel = addSat(bytesPerPixel, planeBytes(step));
    }
    // The operations' working sets: per pixel of the rect one call is given, and per
    // call. A negative declaration counts as 0. The operations run one after another
    // on a tile, so a tile holds one working set at a time: the largest.
    struct WorkingSet {
        int64_t perPixel;
        int64_t perTile;
        const char* name;
    };
    std::vector<WorkingSet> workingSets;
    int64_t largestPerTile = 0;
    int64_t wholeBytesPerPixel = bytesPerPixel;
    for (const OperationPtr& op : operations) {
        const WorkingSet set{std::max<int64_t>(0, op->workingSetBytesPerLevelPixel()),
                             std::max<int64_t>(0, op->workingSetBytesPerTile()), op->name()};
        workingSets.push_back(set);
        largestPerTile = std::max(largestPerTile, set.perTile);
        wholeBytesPerPixel = addSat(wholeBytesPerPixel, set.perPixel);
    }
    // The largest working set over a rect of `area` pixels, and the operation that declares it.
    auto largestWorkingSet = [&workingSets](int64_t area, const char** name = nullptr) {
        int64_t largest = 0;
        if (name != nullptr) {
            *name = nullptr;
        }
        for (const WorkingSet& set : workingSets) {
            const int64_t bytes = addSat(mulSat(area, set.perPixel), set.perTile);
            if (bytes > largest) {
                largest = bytes;
                if (name != nullptr) {
                    *name = set.name;
                }
            }
        }
        return largest;
    };
    // When the buffers alone fit the ceiling, the working sets decide: the message names the
    // largest, unless it belongs to `named`, the operation the error's context names.
    auto decidedBy = [&](int64_t buffers, int64_t area, const char* named) {
        const char* name = nullptr;
        largestWorkingSet(area, &name);
        if (buffers > inputs.ceilingBytes || name == nullptr) {
            return std::string();
        }
        if (named != nullptr && std::strcmp(name, named) == 0) {
            return std::string("; the largest working set is its own");
        }
        return std::string("; the largest working set is ") + name + "'s";
    };

    // A whole-level chain holds every operation's per-pixel working set at once, a
    // deliberately conservative bound, and the largest per-call one.
    auto wholeBuffers = [&](const Rect64& region) { return mulSat(mulSat(region.width, region.height), bytesPerPixel); };
    auto wholeNeed = [&](const Rect64& region) {
        return addSat(mulSat(mulSat(region.width, region.height), wholeBytesPerPixel), largestPerTile);
    };
    auto tooBig = [&](int32_t level, const Rect64& region, const char* prefix) {
        invalid((*whole)->name(), std::string(prefix) + "the operation needs level " + std::to_string(level) +
                " whole in memory: " + bytesText(wholeNeed(region)) + " bytes, above the memory ceiling of " +
                std::to_string(inputs.ceilingBytes) + " bytes" +
                decidedBy(wholeBuffers(region), mulSat(region.width, region.height), (*whole)->name()));
    };

    // What one tile's buffers need: every step's planes, the reader's interleave
    // buffer, every auxiliary's planes and the restriction masks, over the tile
    // grown by the chain's halo.
    const Halo chainHalo = sumHalos(operations);
    int64_t tilePixelBytes = bytesPerPixel;
    // The reader reads every channel in one call when their types agree, into a
    // buffer as large as all the source planes; otherwise one channel per call,
    // into a buffer as large as the widest source plane.
    const bool uniformSource = std::all_of(sourceTypes.begin(), sourceTypes.end(),
                                           [&sourceTypes](DataType t) { return t == sourceTypes.front(); });
    int64_t widestSource = 0;
    for (DataType type : sourceTypes) {
        widestSource = std::max<int64_t>(widestSource, dataTypeSizeBytes(type));
    }
    tilePixelBytes = addSat(tilePixelBytes, uniformSource ? planeBytes(sourceTypes) : widestSource);
    for (const auto& auxiliary : *inputs.auxiliaries) {
        const int64_t count = auxiliary.second->planeCount();
        tilePixelBytes = addSat(tilePixelBytes, mulSat(count, dataTypeSizeBytes(auxiliary.second->planeType())));
    }
    const bool restricted = spec.hasRoi() || spec.hasPolygon() || inputs.hasMaskSource;
    // intersect() holds the tile mask plus one temporary mask of the same size while it
    // applies a polygon or a mask source (one at a time): 2 bytes; the ROI alone needs 1.
    tilePixelBytes = addSat(tilePixelBytes, restricted ? (spec.hasPolygon() || inputs.hasMaskSource ? 2 : 1) : 0);
    auto haloSide = [](int64_t side, int32_t a, int32_t b) { return addSat(side, int64_t(a) + b); };
    // The tile grown by the chain's halo bounds every operation's own input rect.
    auto haloArea = [&](int64_t tileW, int64_t tileH) {
        return mulSat(haloSide(tileW, chainHalo.left, chainHalo.right),
                      haloSide(tileH, chainHalo.top, chainHalo.bottom));
    };
    // One tile's need: its buffers plus the largest working set.
    auto tileNeed = [&](int64_t tileW, int64_t tileH) {
        const int64_t area = haloArea(tileW, tileH);
        return addSat(mulSat(area, tilePixelBytes), largestWorkingSet(area));
    };

    int32_t level = spec.analysisLevel();
    Rect64 region{};
    if (level >= 0) {
        region = requireRegion(regionAtLevel(region0, level, selector, levels));
        if (wholeLevel && wholeNeed(region) > inputs.ceilingBytes) {
            tooBig(level, region, "");
        }
    } else if (!wholeLevel) {
        level = 0;
        region = requireRegion(regionAtLevel(region0, level, selector, levels));
    } else {
        // The finest level whose single tile passes both the whole-level budget and the per-tile bytes. Levels whose
        // mapped region is empty are skipped.
        int32_t coarsest = -1;
        Rect64 coarsestRegion{};
        for (int32_t candidate = 0; candidate < levelCount && level < 0; ++candidate) {
            const Rect64 candidateRegion = regionAtLevel(region0, candidate, selector, levels);
            if (candidateRegion.isEmpty()) {
                continue;
            }
            coarsest = candidate;
            coarsestRegion = candidateRegion;
            if (wholeNeed(candidateRegion) <= inputs.ceilingBytes &&
                tileNeed(candidateRegion.width, candidateRegion.height) <= inputs.ceilingBytes) {
                level = candidate;
                region = candidateRegion;
            }
        }
        if (level < 0) {
            if (coarsest < 0) {
                invalid("the restriction does not intersect the scene");
            }
            if (wholeNeed(coarsestRegion) > inputs.ceilingBytes) {
                tooBig(coarsest, coarsestRegion, "no level fits the memory ceiling: ");
            }
            // The whole-level budget fits there but the tile bytes do not: the tile check below reports it.
            level = coarsest;
            region = coarsestRegion;
        }
    }

    // The grid, one tile for a whole-level chain. A tiled chain producing objects tiles the
    // whole level, so the region's edge is a seam and an object crossing it is carried
    // whole; any other tiles the region.
    const LevelDims& dims = levels[static_cast<size_t>(level)];
    const Rect64 levelRect{0, 0, dims.width, dims.height};
    const bool producesObjects =
        std::any_of(targetLayers.begin(), targetLayers.end(), [](LayerId layer) { return layer.isValid(); });
    const Rect64 gridRect = producesObjects && !wholeLevel ? levelRect : region;
    int32_t tileWidth = 0;
    int32_t tileHeight = 0;
    if (wholeLevel) {
        constexpr int64_t kMax = std::numeric_limits<int32_t>::max();
        if (region.width > kMax || region.height > kMax) {
            invalid((*whole)->name(), "the operation needs level " + std::to_string(level) +
                    " as one tile, whose side does not fit int32");
        }
        tileWidth = static_cast<int32_t>(region.width);
        tileHeight = static_cast<int32_t>(region.height);
    } else {
        tileSizeOfLevel(levels[static_cast<size_t>(level)], *inputs.config, tileWidth, tileHeight);
    }
    TileGrid grid(gridRect, level, tileWidth, tileHeight, selector);

    // One tile's buffers and working set against the ceiling: the grid's largest tile.
    const int64_t tileW = std::min<int64_t>(tileWidth, gridRect.width);
    const int64_t tileH = std::min<int64_t>(tileHeight, gridRect.height);
    const int64_t tileBytes = tileNeed(tileW, tileH);
    if (tileBytes > inputs.ceilingBytes) {
        const int64_t area = haloArea(tileW, tileH);
        invalid("a tile of " + std::to_string(tileW) + " x " + std::to_string(tileH) + " level pixels (" +
                std::to_string(haloSide(tileW, chainHalo.left, chainHalo.right)) + " x " +
                std::to_string(haloSide(tileH, chainHalo.top, chainHalo.bottom)) + " with the chain's halo) needs " +
                bytesText(tileBytes) + " bytes, above the memory ceiling of " + std::to_string(inputs.ceilingBytes) +
                " bytes" + decidedBy(mulSat(area, tilePixelBytes), area, nullptr));
    }

    // The grid's largest tile, and the areas its tiles cover grown by the chain's halo:
    // the largest and their sum.
    int64_t largestTileWidth = 0;
    int64_t largestTileHeight = 0;
    int64_t largestTileArea = 0;
    int64_t gridArea = 0;
    for (int64_t i = 0; i < grid.tileCount(); ++i) {
        const Rect64 tile = grid.tileRectAtLevel(i);
        largestTileWidth = std::max(largestTileWidth, tile.width);
        largestTileHeight = std::max(largestTileHeight, tile.height);
        const int64_t area = haloArea(tile.width, tile.height);
        largestTileArea = std::max(largestTileArea, area);
        gridArea = addSat(gridArea, area);
    }

    // A global-context operation's state figures as its declarations stand: one more
    // tile instance over the largest halo'd tile, and the run's instance over every
    // halo'd tile.
    struct StateFigures {
        int64_t tile;
        int64_t run;
    };
    auto stateFigures = [&](size_t k) {
        const auto planes = static_cast<int32_t>(planeTypes[k].size());
        const int64_t fixed = std::max<int64_t>(0, operations[k]->accumulatedStateBytes(planes));
        return StateFigures{
            addSat(fixed, std::max<int64_t>(0, operations[k]->accumulatedStateBytesOver(largestTileArea, planes))),
            addSat(fixed, std::max<int64_t>(0, operations[k]->accumulatedStateBytesOver(gridArea, planes)))};
    };

    // Each operation's one chance to resolve a parameter of its own, before its state
    // declarations are read for the budget check. Its budget is the ceiling less one
    // tile and every other global-context operation's figures as they stand now: those
    // earlier in the chain resolved, those later not yet. The tile check above leaves
    // the budget non-negative before the others are taken off.
    for (size_t k = 0; k < operations.size(); ++k) {
        int64_t others = 0;
        for (size_t j = 0; j < operations.size(); ++j) {
            if (j != k && operations[j]->needsGlobalContext()) {
                const StateFigures figures = stateFigures(j);
                others = addSat(others, addSat(figures.run, figures.tile));
            }
        }
        const int64_t budget = std::max<int64_t>(0, inputs.ceilingBytes - tileBytes);
        const RunResolution resolution{level,
                                       mulSat(gridRect.width, gridRect.height),
                                       largestTileWidth,
                                       largestTileHeight,
                                       gridArea,
                                       largestTileArea,
                                       static_cast<int32_t>(planeTypes[k].size()),
                                       std::max<int64_t>(0, budget - others)};
        operations[k]->resolveForRun(resolution);
    }

    // The state a global-context operation's instances keep between calls. A tile instance
    // covers at most the largest tile grown by the chain's halo; the run's instance covers
    // every tile so grown. A run holds every operation's run instance, and a pass holds one
    // more tile instance of the operation it runs: the sum of the run instances and the
    // largest tile instance must fit beside one tile.
    std::vector<size_t> globalContextPositions;
    std::vector<int64_t> accumulatedStateBytes;
    std::vector<int64_t> runInstanceStateBytes;
    int64_t stateSum = 0;
    int64_t largestState = 0;
    int64_t largestRunState = 0;
    const char* largestStateName = nullptr;
    for (size_t k = 0; k < operations.size(); ++k) {
        if (operations[k]->needsGlobalContext()) {
            globalContextPositions.push_back(k);
            const StateFigures figures = stateFigures(k);
            const int64_t tileState = figures.tile;
            const int64_t runState = figures.run;
            accumulatedStateBytes.push_back(tileState);
            runInstanceStateBytes.push_back(runState);
            stateSum = addSat(stateSum, runState);
            largestState = std::max(largestState, tileState);
            if (runState > largestRunState) {
                largestRunState = runState;
                largestStateName = operations[k]->name();
            }
        }
    }
    // A saturated need is refused even under a ceiling of int64's maximum, as the executor refuses it.
    const int64_t stateNeed = addSat(tileBytes, addSat(stateSum, largestState));
    if (stateNeed == kInt64Max || stateNeed > inputs.ceilingBytes) {
        invalid(largestStateName,
                "the operation keeps accumulated state: a tile of " + bytesText(tileBytes) +
                " bytes with the global-context operations' state and one more tile instance of the largest needs " +
                bytesText(stateNeed) + " bytes, above the memory ceiling of " + std::to_string(inputs.ceilingBytes) +
                " bytes");
    }

    const bool readsSceneInput = operations.empty() || operations.front()->readsSceneInput();

    return RunPlan{level,
                   selector.scaleOfLevel(level),
                   std::move(grid),
                   std::move(operations),
                   std::move(planeTypes),
                   channels,
                   std::move(targetLayers),
                   chainHalo,
                   std::move(globalContextPositions),
                   std::move(accumulatedStateBytes),
                   std::move(runInstanceStateBytes),
                   restricted,
                   tileBytes,
                   levelRect,
                   region,
                   std::move(provenanceLayers),
                   std::move(provenanceEdges),
                   std::move(admitAtTag),
                   std::move(auxiliaryLayers),
                   readsSceneInput};
}

} // namespace slideio::processor::detail
