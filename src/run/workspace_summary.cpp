// Requirements: UR-API-8, UR-API-2, UR-OBS-1, UR-EXE-10
#include <slideio/processor/run/workspace_summary.hpp>
#include "core/detail/diagnostics.hpp"

#include <pipeline/detail/level_table.hpp>

#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/provenance.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>

#include <slideio/slideio/scene.hpp>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

using Writer = rapidjson::Writer<rapidjson::StringBuffer>;

// The spellings of each enumeration, indexed by enumerator.
constexpr const char* kLayerKinds[] = {"Semantic", "Primitive"};
constexpr const char* kLabelOrigins[] = {"Standard", "WorkspaceLocal", "ImportRegistered"};
constexpr const char* kCompressions[] = {"None", "Lzw", "Deflate"};
constexpr const char* kStatuses[] = {"Pending", "Running", "Complete", "Failed", "Cancelled"};
constexpr const char* kRunBlockers[] = {"None", "Unreadable", "UnresolvedDependency", "DependencyIncomplete",
                                        "DependencyStale"};
static_assert(std::size(kLayerKinds) == static_cast<size_t>(LayerKind::Primitive) + 1);
static_assert(std::size(kLabelOrigins) == static_cast<size_t>(LabelOrigin::ImportRegistered) + 1);
static_assert(std::size(kCompressions) == static_cast<size_t>(RasterCompression::Deflate) + 1);
static_assert(std::size(kStatuses) == static_cast<size_t>(StageStatus::Cancelled) + 1);
static_assert(std::size(kRunBlockers) == static_cast<size_t>(RunBlocker::DependencyStale) + 1);

// The MeasurementKind spellings in enumeration order. A copy: the run module never depends on
// algorithm, which owns them (algorithm/detail/measurement_kinds.hpp); the tests compare the two.
constexpr const char* kMeasurementKinds[] = {"Area",         "Perimeter",       "Centroid",     "BoundingBox",
                                             "IntensityMean", "IntensityStdDev", "IntensityMin", "IntensityMax",
                                             "Shape",         "PlaneMean",       "IntensityIntegrated"};

template <typename Enum, size_t N>
const char* spelling(const char* const (&table)[N], Enum value) {
    const auto index = static_cast<int64_t>(value);
    return index >= 0 && index < static_cast<int64_t>(N) ? table[index] : "Unknown";
}

void writeMember(Writer& w, const char* key, const char* text) {
    w.Key(key);
    w.String(text);
}

void writeMember(Writer& w, const char* key, bool value) {
    w.Key(key);
    w.Bool(value);
}

void writeMember(Writer& w, const char* key, int64_t value) {
    w.Key(key);
    w.Int64(value);
}

void writeMember(Writer& w, const char* key, const std::vector<std::string>& texts) {
    w.Key(key);
    w.StartArray();
    for (const std::string& text : texts) w.String(text.c_str());
    w.EndArray();
}

void writeNullable(Writer& w, const char* key, const char* text) {
    w.Key(key);
    if (text != nullptr) {
        w.String(text);
    } else {
        w.Null();
    }
}

// Embeds a stored JSON text, or writes it as a string when it does not parse.
void writeStoredJson(Writer& w, const char* key, const std::string& text) {
    rapidjson::Document doc;
    doc.Parse<rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag>(text.c_str());
    w.Key(key);
    if (doc.HasParseError()) {
        w.String(text.c_str());
    } else {
        w.RawValue(text.data(), text.size(), doc.GetType());
    }
}

struct SceneSize {
    int64_t width = 0;
    int64_t height = 0;
    int64_t channels = 0;
    int64_t levels = 0;
};

// Describes the workspace's scene; false when the slide file is gone or SlideIO fails.
bool describeScene(Workspace& workspace, SceneSize& out) {
    const std::shared_ptr<slideio::Scene> scene = workspace.scene();
    if (!scene) return false;
    try {
        std::error_code error;
        if (!std::filesystem::exists(std::filesystem::u8path(workspace.slidePath()), error)) return false;
        const std::tuple<int, int, int, int> rect = scene->getRect();
        out.width = std::get<2>(rect);
        out.height = std::get<3>(rect);
        out.channels = scene->getNumChannels();
        out.levels = static_cast<int64_t>(detail::levelTable(*scene).size());
        return true;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return false;
    }
}

void writeSlide(Writer& w, Workspace& workspace) {
    SceneSize size;
    const bool open = describeScene(workspace, size);
    w.Key("slide");
    w.StartObject();
    writeMember(w, "path", workspace.slidePath());
    writeMember(w, "sceneIndex", int64_t{workspace.sceneIndex()});
    writeMember(w, "sceneOpen", open);
    if (open) {
        writeMember(w, "width", size.width);
        writeMember(w, "height", size.height);
        writeMember(w, "channels", size.channels);
        writeMember(w, "levels", size.levels);
    }
    w.EndObject();
}

// The measurement selection an operation of a recorded pipeline runs with: its `measurements`
// parameter, or the default its factory declares; "" for an operation without the parameter.
std::string measurementSelectionOf(const PipelineSpec& pipeline, int32_t index) {
    const char* given = pipeline.operationParameters(index).getString("measurements", nullptr);
    if (given != nullptr) return given;
    const OperationCatalog& catalog = OperationCatalog::instance();
    const char* operation = pipeline.operationName(index);
    if (!catalog.isRegistered(operation)) return std::string();
    const ParameterDescriptor* measurements = nullptr;
    catalog.forEachParameter(
        operation,
        [](const ParameterDescriptor& parameter, void* context) {
            if (std::strcmp(parameter.name(), "measurements") == 0 && parameter.hasDefault()) {
                *static_cast<const ParameterDescriptor**>(context) = &parameter;
            }
        },
        &measurements);
    if (measurements == nullptr) return std::string();
    rapidjson::Document value;
    value.Parse(measurements->defaultJson());
    return !value.HasParseError() && value.IsString() ? value.GetString() : std::string();
}

// Adds the items of a comma-separated selection to `kinds`.
void addKinds(const std::string& selection, std::set<std::string>& kinds) {
    size_t begin = 0;
    while (begin < selection.size()) {
        const size_t end = std::min(selection.find(',', begin), selection.size());
        if (end > begin) kinds.insert(selection.substr(begin, end - begin));
        begin = end + 1;
    }
}

// The kinds in enumeration order; a spelling this version does not know follows them.
std::vector<std::string> inEnumerationOrder(std::set<std::string> kinds) {
    std::vector<std::string> ordered;
    for (const char* kind : kMeasurementKinds) {
        if (kinds.erase(kind) != 0) ordered.emplace_back(kind);
    }
    ordered.insert(ordered.end(), kinds.begin(), kinds.end());
    return ordered;
}

// The names the annotating stages asserted, by the layers those stages declare to annotate.
std::map<int32_t, std::set<std::string>> assertedNamesByLayer(Workspace& workspace) {
    const AnnotationStore& annotations = workspace.store()->annotations();
    std::map<int32_t, std::set<std::string>> names;
    const int32_t count = annotations.assertedMeasurementColumnCount();
    for (int32_t i = 0; i < count; ++i) {
        StageId stage;
        const char* name = nullptr;
        annotations.assertedMeasurementColumnAt(i, stage, name);
        const StageDefinition definition = workspace.stages().definition(stage);
        for (int32_t l = 0; l < definition.annotatedLayerCount(); ++l) {
            names[definition.annotatedLayerAt(l).value()].insert(name);
        }
    }
    return names;
}

bool writesLayer(const StageDefinition& definition, LayerId layer) {
    for (int32_t i = 0; i < definition.writtenLayerCount(); ++i) {
        if (definition.writtenLayerAt(i) == layer) return true;
    }
    return false;
}

void writeLayers(Writer& w, Workspace& workspace) {
    const LayerRegistry& layers = workspace.layers();
    const StageRegistry& stages = workspace.stages();
    const ObjectStore& objects = workspace.store()->objects();
    const std::map<int32_t, std::set<std::string>> asserted = assertedNamesByLayer(workspace);
    w.Key("layers");
    w.StartArray();
    const int32_t count = layers.count();
    for (int32_t i = 0; i < count; ++i) {
        const LayerId layer = layers.at(i);
        const bool isPixel = layer == layers.pixelLayer();
        const LayerKind kind = layers.kind(layer);

        std::vector<std::string> writers;
        std::set<std::string> kinds;
        bool written = layers.wasEverPopulated(layer);
        const int32_t writerCount = layers.writerStageCount(layer);
        for (int32_t s = 0; s < writerCount; ++s) {
            const StageId stage = layers.writerStageAt(layer, s);
            const StageDefinition definition = stages.definition(stage);
            // The store keeps a writer that a redeclaration dropped, so the definition decides. An
            // unreadable stage's definition is empty: its stored rows are all there is, and stand.
            if (!writesLayer(definition, layer) && !stages.isUnreadable(stage)) continue;
            writers.emplace_back(stages.name(stage));
            written = written || stages.status(stage) == StageStatus::Complete;
            for (int32_t o = 0; o < definition.pipeline().operationCount(); ++o) {
                addKinds(measurementSelectionOf(definition.pipeline(), o), kinds);
            }
        }
        const int32_t level = layers.coarsestAnalysisLevel(layer);

        w.StartObject();
        writeMember(w, "name", layers.name(layer));
        writeMember(w, "kind", isPixel ? "Pixel" : spelling(kLayerKinds, kind));
        writeNullable(w, "parent",
                      isPixel || kind == LayerKind::Primitive ? nullptr : layers.name(layers.parent(layer)));
        writeMember(w, "isDropped", layers.isDropped(layer));
        writeMember(w, "objectCount", objects.count(ObjectQuery().layer(layer)));
        writeMember(w, "droppedObjectCount", layers.droppedObjectCount(layer));
        writeMember(w, "writerStages", writers);
        w.Key("analysisLevel");
        // The registry answers 0 both for full resolution and for a layer nothing was written to.
        if (!isPixel && (written || level > 0)) {
            w.Int(level);
        } else {
            w.Null();
        }
        writeMember(w, "declaredMeasurementKinds", inEnumerationOrder(std::move(kinds)));
        const auto names = asserted.find(layer.value());
        writeMember(w, "assertedMeasurementNames",
                    names == asserted.end() ? std::vector<std::string>()
                                            : std::vector<std::string>(names->second.begin(), names->second.end()));
        w.EndObject();
    }
    w.EndArray();
}

// The name of the stage that populated a raster; null while it is not populated.
const char* populatingStage(const RasterRegistry& rasters, const StageRegistry& stages, RasterId raster) {
    if (!rasters.isPopulated(raster)) return nullptr;
    try {
        return stages.name(rasters.writerStage(raster));
    } catch (const InvalidArgumentError&) {
        return nullptr;  // discarded by a running writer since the check above
    }
}

void writeRasters(Writer& w, Workspace& workspace) {
    const StorePtr store = workspace.store();
    const RasterRegistry& rasters = store->rasters();
    w.Key("rasters");
    w.StartArray();
    const int32_t count = rasters.count();
    for (int32_t i = 0; i < count; ++i) {
        const RasterId raster = rasters.at(i);
        const char* writer = populatingStage(rasters, workspace.stages(), raster);
        w.StartObject();
        writeMember(w, "name", rasters.name(raster));
        writeMember(w, "type", dataTypeName(rasters.planeType(raster)));
        writeMember(w, "planes", int64_t{rasters.planeCount(raster)});
        writeMember(w, "compression", spelling(kCompressions, rasters.compression(raster)));
        writeMember(w, "isPopulated", writer != nullptr);
        writeNullable(w, "writerStage", writer);
        w.EndObject();
    }
    w.EndArray();
}

void writeStages(Writer& w, Workspace& workspace) {
    const StageRegistry& stages = workspace.stages();
    const StorePtr store = workspace.store();
    const StageStateReader& states = store->stageStates();
    w.Key("stages");
    w.StartArray();
    const int32_t count = stages.count();
    for (int32_t i = 0; i < count; ++i) {
        const StageId stage = stages.at(i);
        w.StartObject();
        writeMember(w, "name", stages.name(stage));
        writeMember(w, "status", spelling(kStatuses, stages.status(stage)));
        writeMember(w, "isStale", stages.isStale(stage));
        writeMember(w, "staleSinceUnixMs", states.staleSinceUnixMs(stage));
        w.Key("dependencies");
        w.StartArray();
        const int32_t dependencies = stages.dependencyCount(stage);
        for (int32_t d = 0; d < dependencies; ++d) {
            w.StartObject();
            writeMember(w, "stage", stages.name(stages.dependencyAt(stage, d)));
            writeMember(w, "explicit", stages.isExplicitDependency(stage, d));
            w.EndObject();
        }
        w.EndArray();
        // isRunnable() is defined as this being None; one call keeps the two members in step.
        const char* blockedBy = nullptr;
        const RunBlocker blocker = stages.runBlocker(stage, blockedBy);
        writeMember(w, "isRunnable", blocker == RunBlocker::None);
        w.Key("runBlocker");
        if (blocker == RunBlocker::None) {
            w.Null();
        } else {
            w.StartObject();
            writeMember(w, "reason", spelling(kRunBlockers, blocker));
            writeNullable(w, "stage", blockedBy);
            w.EndObject();
        }
        writeMember(w, "outcome", states.outcome(stage));
        const std::string counters = states.counters(stage);
        if (counters.empty()) {
            writeNullable(w, "counters", nullptr);
        } else {
            writeStoredJson(w, "counters", counters);
        }
        writeStoredJson(w, "record", stages.configuration(stage));
        w.EndObject();
    }
    w.EndArray();
}

void writeVocabulary(Writer& w, const VocabularyRegistry& vocabulary) {
    w.Key("vocabulary");
    w.StartArray();
    const int32_t count = vocabulary.count();
    for (int32_t i = 0; i < count; ++i) {
        const LabelId label = vocabulary.at(i);
        w.StartObject();
        writeMember(w, "name", vocabulary.name(label));
        writeMember(w, "origin", spelling(kLabelOrigins, vocabulary.origin(label)));
        w.EndObject();
    }
    w.EndArray();
}

std::string summaryJson(Workspace& workspace) {
    const StorePtr store = workspace.store();
    rapidjson::StringBuffer sb;
    Writer w(sb);
    w.StartObject();
    writeMember(w, "summaryVersion", int64_t{1});
    writeMember(w, "workspacePath", workspace.path());
    writeMember(w, "isReadOnly", workspace.isReadOnly());
    writeSlide(w, workspace);
    w.Key("pixelSize");
    w.StartObject();
    w.Key("um");
    w.Double(workspace.pixelSizeMicrons());
    writeMember(w, "overridden", workspace.pixelSizeOverridden());
    w.EndObject();
    const Provenance provenance = store->provenance();
    w.Key("provenance");
    w.StartObject();
    writeMember(w, "slideId", provenance.slideId());
    writeMember(w, "libraryVersion", provenance.libraryVersion());
    writeMember(w, "created", provenance.createdAtUnixMs());
    w.EndObject();
    writeLayers(w, workspace);
    writeRasters(w, workspace);
    writeStages(w, workspace);
    writeVocabulary(w, store->vocabulary());
    const ObjectStore& objects = store->objects();
    std::vector<std::string> names;
    const int32_t nameCount = objects.measurementNameCount();
    for (int32_t i = 0; i < nameCount; ++i) names.emplace_back(objects.measurementNameAt(i));
    writeMember(w, "measurementNames", names);
    w.EndObject();
    return std::string(sb.GetString(), sb.GetSize());
}

} // namespace

int32_t describeWorkspace(Workspace& workspace, char* buffer, int32_t capacity) {
    std::string json;
    try {
        json = summaryJson(workspace);
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        throw InternalError("describeWorkspace: serialisation failed", context);
    }
    const int32_t length = static_cast<int32_t>(json.size());
    if (buffer != nullptr && capacity > 0) {
        const int32_t n = length < capacity - 1 ? length : capacity - 1;
        std::memcpy(buffer, json.data(), static_cast<size_t>(n));
        buffer[n] = '\0';
    }
    return length;
}

} // namespace slideio::processor
