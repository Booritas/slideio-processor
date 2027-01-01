// Requirements: UR-STG-3, UR-STG-5, UR-STG-6, UR-STG-7, UR-STG-10, UR-STG-14, UR-EXE-1, UR-EXE-4, UR-EXE-5, UR-EXE-10, UR-RES-20, UR-RES-21, UR-SEG-6, UR-SEG-11, UR-SEG-14
#include "core/detail/diagnostics.hpp"

#include <slideio/processor/workspace/stage_runner.hpp>

#include <workspace/detail/rule_context.hpp>
#include <workspace/detail/run_fault.hpp>
#include <workspace/detail/run_slot.hpp>
#include <workspace/detail/stage_record.hpp>

#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geojson.hpp>
#include <slideio/processor/core/log.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/masks/scene_raster_source.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <pipeline/detail/level_table.hpp>
#include <pipeline/detail/pipeline_impl.hpp>
#include <slideio/processor/pipeline/tile_grid.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/geojson_import.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <storage/detail/vocabulary_import.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <atomic>
#include <exception>
#include <filesystem>
#include <ios>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

RunSlot::RunSlot(Workspace& workspace, const char* stageName) : workspace_(workspace) {
    if (!takeRunSlot(workspace)) {
        ErrorContext context;
        context.stageName = stageName;
        throw StageError((std::string("stage \"") + stageName +
                          "\" cannot run: another stage is running in this workspace")
                             .c_str(),
                         context);
    }
}

RunSlot::~RunSlot() { releaseRunSlot(workspace_); }

} // namespace detail

namespace {

[[noreturn]] void throwStage(const std::string& stage, const std::string& message) {
    ErrorContext context;
    context.stageName = stage.c_str();
    throw StageError(message.c_str(), context);
}

// The binding of a label mask in the pipeline that imports it, and the measurement that holds
// an object's mask value.
constexpr const char* kMaskBinding = "mask";
constexpr const char* kMaskValue = "maskValue";

// The longest outcome text stored, in bytes.
constexpr size_t kMaxOutcomeBytes = 4096;

// Cuts UTF-8 text to at most kMaxOutcomeBytes, never inside a character.
void truncateOutcome(std::string& text) {
    if (text.size() <= kMaxOutcomeBytes) return;
    size_t end = kMaxOutcomeBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    text.resize(end);
}

// Gives the vocabulary a stage's import policy for the duration of an import and puts the
// previous one back. The policy is stored, so it is written only where the two differ.
class ImportPolicyScope {
public:
    ImportPolicyScope(VocabularyRegistry& vocabulary, ImportPolicy policy, const std::string& stage)
        : vocabulary_(vocabulary), stage_(stage), previous_(vocabulary.importPolicy()) {
        if (policy == previous_) return;
        vocabulary_.setImportPolicy(policy);
        changed_ = true;
    }
    ImportPolicyScope(const ImportPolicyScope&) = delete;
    ImportPolicyScope& operator=(const ImportPolicyScope&) = delete;
    // The way out of a failed import: an error of its own is logged, not thrown.
    ~ImportPolicyScope() {
        try {
            restore();
        } catch (const std::exception& e) {
            logMessage(LogLevel::Error, "StageRunner: stage \"%s\": restoring the import policy failed: %s",
                       stage_.c_str(), e.what());
        }
    }
    void restore() {
        if (!changed_) return;
        vocabulary_.setImportPolicy(previous_);
        changed_ = false;
    }

private:
    VocabularyRegistry& vocabulary_;
    const std::string& stage_;
    const ImportPolicy previous_;
    bool changed_ = false;
};

// Binds a stage's edge writer to the context of its rule for the duration of the pass. The
// context outlives a failed run's discard, and a writer flushes as it is destroyed: one the
// context still held would store its pending edges after the discard.
class EdgeBindingScope {
public:
    EdgeBindingScope(detail::StageRuleContext& context, const EdgeWriterPtr& writer) : context_(context) {
        context_.bindEdges(writer);
    }
    EdgeBindingScope(const EdgeBindingScope&) = delete;
    EdgeBindingScope& operator=(const EdgeBindingScope&) = delete;
    ~EdgeBindingScope() { context_.bindEdges(nullptr); }

private:
    detail::StageRuleContext& context_;
};

// Binds a stage's raster writer, if it has one, to the context of its rule for the duration
// of the pass, so that the context never holds a writer the run has abandoned.
class RasterBindingScope {
public:
    RasterBindingScope(detail::StageRuleContext& context, RasterWriter* writer) : context_(context) {
        context_.bindRaster(writer);
    }
    RasterBindingScope(const RasterBindingScope&) = delete;
    RasterBindingScope& operator=(const RasterBindingScope&) = delete;
    ~RasterBindingScope() { context_.bindRaster(nullptr); }

private:
    detail::StageRuleContext& context_;
};

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
std::atomic<bool> gFailNextRecording{false};
std::atomic<bool> gFailNextRerunDiscard{false};
#endif

} // namespace

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
void detail::failNextStageFailureRecordingForTesting() noexcept { gFailNextRecording.store(true); }

void detail::failNextRerunDiscardForTesting() noexcept { gFailNextRerunDiscard.store(true); }
#endif

class StageRunner::Impl {
public:
    Impl(Workspace& workspaceIn, StageId stageIn) : workspace(workspaceIn), stage(stageIn) {
        StageRegistry& registry = workspace.stages();
        registry.isUnreadable(stage);  // throws InvalidArgumentError for an unknown stage
        name = registry.name(stage);
        noteStatus();
    }

    // Decision 2: whether a run now replaces an earlier one.
    void noteStatus() { rerun = workspace.stages().status(stage) != StageStatus::Pending; }

    // The first refusal; it needs no run slot.
    void checkWritable() const {
        if (workspace.isReadOnly()) {
            const std::string message =
                detail::withPath("stage \"" + name + "\" cannot run: the workspace is read-only", workspace.path());
            throw IoError(message.c_str(), contextOf(nullptr));
        }
    }

    // The refusals made while the caller holds the run slot, in §4.4's order, but for the
    // last, prepare(). Each leaves the stage as it was: nothing has been written yet. An
    // error of the reads themselves (a closed workspace) is raised for this stage too.
    void gate() {
        try {
            noteStatus();  // again under the slot: no other run can change it from here
            const StageRegistry& registry = workspace.stages();
            // One locked call, so a declaration on another thread cannot land between a
            // count and its accessor: the reasons come back in §4.4's order.
            const char* about = nullptr;
            switch (registry.runBlocker(stage, about)) {
            case RunBlocker::None:
                break;
            case RunBlocker::Unreadable:
                throwStage(name, "stage \"" + name + "\" cannot run: its stored record could not be read");
            case RunBlocker::UnresolvedDependency:
                throwStage(name, "stage \"" + name + "\" cannot run: its dependency \"" + about + "\" is not declared");
            case RunBlocker::DependencyIncomplete:
                throwStage(name, "stage \"" + name + "\" cannot run: its dependency \"" + about + "\" is not complete");
            case RunBlocker::DependencyStale:
                throwStage(name, "stage \"" + name + "\" cannot run: its dependency \"" + about + "\" is stale");
            }
            checkRasterOwnership(registry.definition(stage));
        } catch (...) {
            rethrowForStage("\" cannot run");
        }
    }

    // A raster another stage populated stays that stage's until it is discarded (ruling
    // S47). RasterRegistry::writerForStage() refuses it too, but only inside the run,
    // after a re-run has discarded this stage's output; this read-only check refuses it
    // first. A populated row whose file is missing is left to writerForStage().
    void checkRasterOwnership(const StageDefinition& definition) const {
        if (!definition.writesAnyRaster()) return;
        const RasterRegistry& rasters = workspace.store()->rasters();
        const RasterId raster = definition.writtenRaster();
        if (!rasters.isPopulated(raster)) return;
        const StageId writer = rasters.writerStage(raster);
        if (writer == stage) return;
        const StageRegistry& registry = workspace.stages();
        bool known = false;
        for (int32_t i = 0; i < registry.count() && !known; ++i) known = registry.at(i) == writer;
        const std::string writerName =
            known ? "stage \"" + std::string(registry.name(writer)) + "\"" : "stage " + std::to_string(writer.value());
        throwStage(name, "stage \"" + name + "\" cannot run: its raster \"" + rasters.name(raster) +
                             "\" was written by " + writerName + ", which alone may write it until it is discarded");
    }

    // What the run reads from, built and validated at the gate. The Pipeline holds raw
    // pointers to the mask and the sources, so it is declared last and destroyed first.
    struct Prepared {
        std::optional<StageDefinition> definition;
        StorePtr store;
        TileMaskSourcePtr mask;  // null when the stage is unrestricted
        // One per layer-raster binding: the filtering object source of a query-bound
        // binding, null for a plain one. Declared before `sources`, which borrow them.
        std::vector<std::shared_ptr<ObjectSource>> filtered;
        std::vector<TileRasterSourcePtr> sources;  // the layer-backed first, then the stored; or a label mask
        std::unique_ptr<Pipeline> pipeline;  // null for a GeoJSON import and an object stage
        // An object stage's; null for any other. The rule may keep what the context gave it, so
        // it is declared after it and destroyed first.
        std::unique_ptr<detail::StageRuleContext> context;
        ObjectRulePtr rule;
    };

    // The last refusal (decision 6): the stage's Pipeline is built, bound to its written
    // layers, its auxiliary rasters and its mask, and validated, before anything is
    // written. Whether every object-producing operation targets a written layer is the
    // pipeline's check alone. A failure here is a refusal, raised for this stage, and the
    // stage is left as it was. Nothing built here writes: the mask and the sources read
    // per tile. The sinks are attached after the re-run preparation; validate() does not
    // consult them.
    Prepared prepare() const {
        std::string cancelled = "\" was cancelled";  // an import's names its file, as execute()'s does
        std::string failure = "\" cannot run: preparing its pipeline failed";
        try {
            Prepared prepared;
            prepared.definition.emplace(workspace.stages().definition(stage));
            prepared.store = workspace.store();
            const StageDefinition& definition = *prepared.definition;
            if (definition.hasImport()) {
                cancelled = detail::withPath(cancelled + " importing its file", definition.importPath());
            }
            cancel.throwIfCancelled();  // a cancelled token refuses the run before anything changes
            if (definition.hasImport()) {
                if (definition.importKind() == ImportKind::LabelMask) {
                    prepareMaskImport(prepared);
                } else {
                    checkImportFile(definition.importPath());
                    checkGeoJsonContent(*prepared.store, definition);
                }
                cancel.throwIfCancelled();  // one that arrived during the checks
                return prepared;
            }
            if (definition.hasObjectRule()) {
                failure = "\" cannot run: preparing its object rule failed";
                prepareObjects(prepared);
                cancel.throwIfCancelled();  // one that arrived during the checks
                return prepared;
            }
            Store& store = *prepared.store;
            const LayerRegistry& layers = workspace.layers();
            if (definition.hasLayerRestriction()) {
                const LayerId source = definition.layerRestriction();
                // A layer written at level 0 has no half-step: its edges are exact
                // (docs/superpowers/specs/sds/01-core.md, "The fill rule is pinned, and it
                // is conservative": "For a `cells` layer written at level 0 the half-step
                // is 0 and the radius is 0").
                const int32_t sourceLevel = layers.coarsestAnalysisLevel(source);
                const double halfStep =
                    sourceLevel == 0 ? 0.0 : LevelSelector(workspace.scene()).scaleOfLevel(sourceLevel) / 2.0;
                prepared.mask = makeLayerMaskSource(store.objects(), source, halfStep);
            }
            for (int32_t i = 0; i < definition.rasterLayerCount(); ++i) {
                const ObjectQuery& query = definition.rasterQueryAt(i);
                if (detail::canonicalQueryText(query).empty()) {
                    prepared.filtered.push_back(nullptr);
                    prepared.sources.push_back(makeLayerRasterSource(store.objects(), definition.rasterLayerAt(i),
                                                                     definition.rasterContentAt(i)));
                } else {
                    prepared.filtered.push_back(makeFilteredObjectSource(store.objects(), query));
                    prepared.sources.push_back(makeLayerRasterSource(*prepared.filtered.back(),
                                                                     definition.rasterLayerAt(i),
                                                                     definition.rasterContentAt(i)));
                }
            }
            for (int32_t i = 0; i < definition.readRasterCount(); ++i) {
                prepared.sources.push_back(store.rasters().sourceFor(definition.readRasterAt(i)));
            }
            Pipeline& pipeline = makePipeline(prepared, definition.pipeline());
            size_t next = 0;
            for (int32_t i = 0; i < definition.rasterLayerCount(); ++i) {
                pipeline.auxiliaryRaster(definition.rasterBindingAt(i), prepared.sources[next++].get(),
                                         definition.rasterLayerAt(i));
            }
            for (int32_t i = 0; i < definition.readRasterCount(); ++i) {
                pipeline.auxiliaryRaster(definition.readRasterBindingAt(i), prepared.sources[next++].get());
            }
            pipeline.validate();
            checkProvenanceLayers(prepared);
            checkAnnotatedLayer(prepared);
            cancel.throwIfCancelled();  // one that arrived during the preparations
            return prepared;
        } catch (const CancelledError& e) {
            // The GeoJSON file check has already named this stage and its file.
            if (name == e.stageName()) throw;
            rethrowForStage(failure.c_str(), cancelled.c_str());
        } catch (...) {
            rethrowForStage(failure.c_str(), cancelled.c_str());
        }
    }

    // Builds prepared.pipeline from `spec`, bound to the stage's mask and written layers; the
    // auxiliary rasters are the caller's to bind.
    Pipeline& makePipeline(Prepared& prepared, const PipelineSpec& spec) const {
        const StageDefinition& definition = *prepared.definition;
        const LayerRegistry& layers = workspace.layers();
        prepared.pipeline = std::make_unique<Pipeline>(workspace.scene(), workspace.scratchConfiguration(), spec);
        Pipeline& pipeline = *prepared.pipeline;
        pipeline.memoryBudget(workspace.memoryBudget()).stageName(name.c_str()).maskSource(prepared.mask.get());
        // Only a stored override: without one the pipeline keeps the scene's own value.
        if (workspace.pixelSizeOverridden()) pipeline.pixelSizeMicrons(workspace.pixelSizeMicrons());
        for (int32_t i = 0; i < definition.writtenLayerCount(); ++i) {
            pipeline.bindLayer(layers.name(definition.writtenLayerAt(i)), definition.writtenLayerAt(i));
        }
        return pipeline;
    }

    // Creates and validates an object stage's rule and what it reads the workspace through.
    // Writes nothing: the rule registers its labels in runObjects(). What the rule or the
    // catalog objects to is the refusal's own text, not its cause.
    void prepareObjects(Prepared& prepared) const {
        const StageDefinition& definition = *prepared.definition;
        const std::string refusal = "stage \"" + name + "\" cannot run: ";
        const LayerRegistry& layers = workspace.layers();
        const ObjectQuery& selection = definition.selection();
        const LayerId layer = selection.layerValue();
        if (!layers.exists(layer) || layers.kind(layer) != LayerKind::Semantic) {  // declare() refused it too
            throwStage(name, refusal + "its selection's layer is not a semantic layer");
        }
        try {
            prepared.rule = OperationCatalog::instance().createRule(definition.objectRuleName(),
                                                                    definition.objectRuleParameters());
            if (selection.hasLabel() && !prepared.store->vocabulary().isRecognised(selection.labelValue())) {
                throwStage(name, refusal + "its selection filters on label " +
                                     std::to_string(selection.labelValue().value()) +
                                     ", which this library's vocabulary does not know");
            }
            checkWrittenRaster(definition, prepared.store->rasters());
            prepared.context = std::make_unique<detail::StageRuleContext>(workspace, *prepared.store, cancel);
            prepared.rule->validate(*prepared.context, detail::DefinitionView(definition, layers));
        } catch (const InvalidArgumentError& e) {
            throwStage(name, refusal + causeOf(e));
        }
    }

    // An object stage declares a raster exactly when its rule writes one, and of the format
    // the rule writes. Throws InvalidArgumentError otherwise.
    static void checkWrittenRaster(const StageDefinition& definition, const RasterRegistry& rasters) {
        const std::string rule = definition.objectRuleName();
        DataType type = DataType::Unknown;
        int32_t planeCount = 0;
        const bool writes = OperationCatalog::instance().ruleWritesRaster(rule.c_str(), type, planeCount);
        if (!definition.writesAnyRaster()) {
            if (!writes) return;
            throw InvalidArgumentError(
                (rule + " writes a raster, which the stage does not declare with writesRaster").c_str());
        }
        const RasterId raster = definition.writtenRaster();
        const std::string quoted = std::string("raster \"") + rasters.name(raster) + "\"";
        if (!writes) {
            throw InvalidArgumentError(("writes " + quoted + ", which " + rule + " does not write").c_str());
        }
        const DataType declaredType = rasters.planeType(raster);
        const int32_t declaredPlanes = rasters.planeCount(raster);
        if (declaredType == type && declaredPlanes == planeCount) return;
        const auto format = [](DataType sample, int32_t planes) {
            return std::string(dataTypeName(sample)) + " with " + std::to_string(planes) +
                   (planes == 1 ? " plane" : " planes");
        };
        throw InvalidArgumentError((quoted + " is " + format(declaredType, declaredPlanes) + "; " + rule +
                                    " writes " + format(type, planeCount))
                                       .c_str());
    }

    // A label mask as its file describes it.
    struct MaskImage {
        std::shared_ptr<slideio::Scene> scene;
        int64_t width = 0;
        int64_t height = 0;
        int32_t channels = 0;
        DataType type = DataType::Unknown;  // of channel 0
    };

    // Opens scene 0 of a label mask's file. Any failure is a refusal with SlideIO's text as
    // its cause.
    MaskImage openMask(const char* path) const {
        try {
            MaskImage mask;
            const std::shared_ptr<slideio::Slide> file = slideio::openSlide(path, "");
            if (file && file->getNumScenes() > 0) mask.scene = file->getScene(0);
            if (!mask.scene) refuseMask("its label mask holds no image", path);
            const std::tuple<int, int, int, int> rect = mask.scene->getRect();
            mask.width = std::get<2>(rect);
            mask.height = std::get<3>(rect);
            mask.channels = mask.scene->getNumChannels();
            if (mask.channels > 0) {
                mask.type = dataTypeFromSlideio(static_cast<int32_t>(mask.scene->getChannelDataType(0)));
            }
            return mask;
        } catch (const ProcessorError&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& e) {
            const std::string cause = detail::diagnosticText(e);
            throw StageError(
                detail::withPath("stage \"" + name + "\" cannot run: its label mask cannot be opened", path).c_str(),
                contextOf(cause.c_str()));
        }
    }

    [[noreturn]] void refuseMask(const std::string& problem, const char* path) const {
        throwStage(name, detail::withPath("stage \"" + name + "\" cannot run: " + problem, path));
    }

    // Opens and checks the stage's label mask and builds the pipeline that traces it: at the
    // slide level whose size the mask has, the mask's samples in place of the slide's, one
    // object for each connected region of one value. No slide pixel is read.
    void prepareMaskImport(Prepared& prepared) const {
        const StageDefinition& definition = *prepared.definition;
        const char* path = definition.importPath();
        try {
            MaskImage mask = openMask(path);
            if (mask.channels != 1) {
                refuseMask("its label mask has " + std::to_string(mask.channels) + " channels; it must have one", path);
            }
            if (mask.type == DataType::Int64 || mask.type == DataType::UInt64) {
                refuseMask(std::string("its label mask has type ") + dataTypeName(mask.type) +
                               "; 64-bit label samples are not supported",
                           path);
            }
            if (!DataTypeSet::integerTypes().contains(mask.type)) {
                refuseMask(std::string("its label mask has type ") + dataTypeName(mask.type) +
                               "; the samples must be integers",
                           path);
            }
            const std::vector<detail::LevelDims> levels = detail::levelTable(*workspace.scene());
            const auto sizeText = [](int64_t width, int64_t height) {
                return std::to_string(width) + " x " + std::to_string(height);
            };
            int32_t level = -1;
            std::string sizes;
            for (size_t i = 0; i < levels.size(); ++i) {
                if (level < 0 && levels[i].width == mask.width && levels[i].height == mask.height) {
                    level = static_cast<int32_t>(i);
                }
                sizes += (i == 0 ? "" : ", ") + sizeText(levels[i].width, levels[i].height);
            }
            if (level < 0) {
                refuseMask("its label mask is " + sizeText(mask.width, mask.height) +
                               " pixels, the size of no level of the slide (" + sizes + ")",
                           path);
            }
            PipelineSpec spec;
            spec.analysisLevel(level)
                .operation("pixel.from_auxiliary", OperationParameters()
                                                       .setString("auxiliaryName", kMaskBinding)
                                                       .setInt("plane", 0)
                                                       .setString("outputType", dataTypeName(mask.type)))
                .operation("segment.contours",
                           OperationParameters()
                               .setString("valueMode", "Distinct")
                               .setString("valueMeasurement", kMaskValue)
                               .setString("targetLayer", workspace.layers().name(definition.writtenLayerAt(0))));
            prepared.sources.push_back(
                makeSceneRasterSource(std::move(mask.scene), 0, detail::scaleOfLevel(levels, level)));
            Pipeline& pipeline = makePipeline(prepared, spec);
            pipeline.auxiliaryRaster(kMaskBinding, prepared.sources.back().get());
            pipeline.validate();
            checkMaskLabels(*prepared.store, definition);
        } catch (...) {
            rethrowForStage(
                detail::withPath("\" cannot run: preparing the import of its label mask failed", path).c_str());
        }
    }

    // Refuses a file that is missing or cannot be opened, before a re-run discards what an
    // earlier import stored.
    void checkImportFile(const char* path) const {
        try {
            const GeoJsonReader reader(path);  // opens the file and parses nothing
            std::error_code ignored;
            // Some platforms open a directory as a file.
            if (std::filesystem::is_directory(std::filesystem::u8path(path), ignored)) {
                throw IoError(detail::withPath("the path is a directory", path).c_str());
            }
        } catch (...) {
            rethrowForStage(detail::withPath("\" cannot run: its file cannot be read", path).c_str());
        }
    }

    // Refuses a GeoJSON file that does not parse, or under the stage's Strict holds a label
    // the vocabulary lacks, before a re-run discards what an earlier import stored. Writes
    // nothing. What only writing finds is for the import itself to judge.
    void checkGeoJsonContent(const Store& store, const StageDefinition& definition) const {
        const char* path = definition.importPath();
        try {
            GeoJsonImporter::validate(store, path, definition.importPolicyValue(), cancel);
        } catch (...) {
            rethrowForStage(detail::withPath("\" cannot run: its file cannot be imported", path).c_str(),
                            detail::withPath("\" was cancelled importing its file", path).c_str());
        }
    }

    // Storage accepts a derived-from edge only from an object of a semantic layer other
    // than the pixel layer to an object of an undropped primitive layer, and a parent edge
    // only between two semantic layers where the parent's is a proper ancestor of the
    // child's (a Contains tag; a NoEdge tag stores none and needs only the layer raster). The edges are
    // asserted at the end of the run, so a stage whose layers storage would refuse is
    // refused here instead, before anything is written. An operation tags objects when it
    // names a provenance binding (null when its derivedFromEdges parameter is false). The
    // binding must be one of the stage's layer rasters: validate() checks that only when
    // an edge sink is bound, and the run binds the stage's EdgeWriter after this gate.
    // The operations are the ones validate() built for the run plan, not created again.
    void checkProvenanceLayers(const Prepared& prepared) const {
        const StageDefinition& definition = *prepared.definition;
        const LayerRegistry& layers = workspace.layers();
        const detail::RunPlan& plan = detail::PipelineAccess::plan(*prepared.pipeline);
        for (size_t k = 0; k < plan.operations.size(); ++k) {
            const Operation* operation = plan.operations[k].get();
            const char* binding = operation->provenanceBinding();
            if (binding == nullptr) continue;
            LayerId provenance;
            for (int32_t b = 0; b < definition.rasterLayerCount(); ++b) {
                if (std::string(definition.rasterBindingAt(b)) == binding) provenance = definition.rasterLayerAt(b);
            }
            ErrorContext context = contextOf(nullptr);
            context.operationName = operation->name();
            if (!provenance.isValid()) {
                throw InvalidArgumentError((std::string("stage \"") + name + "\": operation \"" + operation->name() +
                                            "\" tags objects with binding \"" + binding +
                                            "\", which is not a layer raster")
                                               .c_str(),
                                           context);
            }
            // The edges are asserted from the operation's own target layer (the run plan's,
            // which validate() resolved); what the stage's other producers write is theirs.
            const LayerId target = plan.targetLayers[k];
            const std::string prefix = std::string("operation \"") + operation->name() + "\" tags objects with " +
                                       "binding \"" + binding + "\" (layer \"" + layers.name(provenance) +
                                       "\") and writes layer \"" + layers.name(target) + "\"";
            switch (plan.provenanceEdges[k]) {
            case EmitEdge::NoEdge: break; // admission only: no edge is stored
            case EmitEdge::DerivedFrom:
                if (layers.kind(provenance) != LayerKind::Primitive || layers.isDropped(provenance)) {
                    throw InvalidArgumentError((prefix +
                                                "; the provenance layer is not an undropped primitive layer, so its "
                                                "derived-from edges cannot be stored")
                                                   .c_str(),
                                               context);
                }
                if (layers.kind(target) != LayerKind::Semantic || target == layers.pixelLayer()) {
                    throw InvalidArgumentError(
                        (prefix + "; layer \"" + layers.name(target) +
                         "\" is not a semantic layer, so its derived-from edges cannot be stored")
                            .c_str(),
                        context);
                }
                break;
            case EmitEdge::Contains:
                // The checks EdgeWriter::assertParent makes: both layers semantic, the
                // target a proper ancestor of the tagged layer.
                if (layers.kind(provenance) != LayerKind::Semantic || provenance == layers.pixelLayer() ||
                    layers.isDropped(provenance)) {
                    throw InvalidArgumentError((prefix +
                                                "; the tagged layer is not an undropped semantic layer, so its "
                                                "parent edges cannot be stored")
                                                   .c_str(),
                                               context);
                }
                if (layers.kind(target) != LayerKind::Semantic || target == layers.pixelLayer()) {
                    throw InvalidArgumentError((prefix + "; layer \"" + layers.name(target) +
                                                "\" is not a semantic layer, so its parent edges cannot be stored")
                                                   .c_str(),
                                               context);
                }
                if (!layers.isAbove(provenance, target)) {
                    throw InvalidArgumentError((prefix + "; layer \"" + layers.name(target) +
                                                "\" is not a proper ancestor of layer \"" + layers.name(provenance) +
                                                "\", so its parent edges cannot be stored")
                                                   .c_str(),
                                               context);
                }
                break;
            }
        }
    }

    // Whether an operation asserts measurements on the objects of a layer it reads: it
    // produces none, and its catalog entry declares the raster binding `objects`, the one
    // measure.intensity names its measured objects by. An operation that only reads a
    // raster, such as pixel.from_auxiliary, declares its binding under another name.
    static bool assertsMeasurements(const Operation& operation) {
        if (operation.producesObjects()) return false;
        bool declaresObjects = false;
        OperationCatalog::instance().forEachParameter(
            operation.name(),
            [](const ParameterDescriptor& parameter, void* context) {
                if (parameter.type() == ParameterType::RasterBinding && std::string(parameter.name()) == "objects") {
                    *static_cast<bool*>(context) = true;
                }
            },
            &declaresObjects);
        return declaresObjects;
    }

    // describeWorkspace() finds the names a stage asserted through the layers it declares to
    // annotate, so a stage that asserts measurements and declares none is refused.
    void checkAnnotatedLayer(const Prepared& prepared) const {
        if (prepared.definition->annotatedLayerCount() > 0) return;
        for (const auto& operation : detail::PipelineAccess::plan(*prepared.pipeline).operations) {
            if (!assertsMeasurements(*operation)) continue;
            ErrorContext context = contextOf(nullptr);
            context.operationName = operation->name();
            throw InvalidArgumentError((std::string("stage \"") + name + "\": operation \"" + operation->name() +
                                        "\" asserts measurements on the objects of a layer, so the stage must "
                                        "declare that layer with annotatesLayer")
                                           .c_str(),
                                       context);
        }
    }

    // Sets the stage Running and clears the counters of its previous run, in one
    // transaction: neither an observer nor a crash ever leaves one without the other. The
    // status goes first, so both journalled events carry Running.
    void markRunning(Store& store) const {
        StageStateWriter& writer = store.stageStateWriter();
        StageStateWriter::Batch batch(writer);
        writer.setStatus(stage, StageStatus::Running);
        writer.setCounters(stage, "");
        batch.commit();
    }

    // Stores the counters of the run and sets the stage Complete, in one transaction, for
    // the same reason. The status goes last: Complete is the last event of a run.
    void markComplete(Store& store) const {
        StageStateWriter& writer = store.stageStateWriter();
        StageStateWriter::Batch batch(writer);
        writer.setCounters(stage, countersJson().c_str());
        writer.setStatus(stage, StageStatus::Complete);
        batch.commit();
    }

    // Decision 3, last step of a re-run, after the stage is set Running: the prior output
    // goes. A crash part-way leaves the stage Running, which the next run treats as a re-run.
    void discardPriorOutput(Store& store) {
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        if (gFailNextRerunDiscard.exchange(false)) throw IoError("injected re-run discard fault");
#endif
        store.objects().discardStage(stage);
        store.edges().discardEdgesOfStage(stage);
        store.annotations().discardAnnotationsOfStage(stage);
        store.rasters().discardRasterOfStage(stage);
    }

    void resetCounters() noexcept {
        objects = 0;
        edges = 0;
        derived = 0;
        truncated = 0;
        dropped = 0;
        removed = 0;
        keptWhole = 0;
        oversize = 0;
        merged = 0;
        imported = 0;
        registered = 0;
        skipped = 0;
        annotated = 0;
        unannotated = 0;
    }

    // Decision 5, best effort: each step is tried whatever the one before did, and a step
    // that throws is logged naming the stage. Nothing here throws, so the exception being
    // handled stays the one that propagates. `status` is Failed or Cancelled.
    void recordFailure(Store& store, RasterWriterPtr& rasterWriter, StageStatus status,
                       const std::string& outcome) noexcept {
        // A step after the pipeline (the analysis level, the status) may fail once
        // the counts are taken; a failed run reports none of them.
        resetCounters();
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        injectFault = gFailNextRecording.exchange(false);
#endif
        guarded("abandoning the raster writer", [&] { rasterWriter.reset(); });
        guarded("discarding its objects", [&] { store.objects().discardStage(stage); });
        guarded("discarding its edges", [&] { store.edges().discardEdgesOfStage(stage); });
        guarded("discarding its annotations", [&] { store.annotations().discardAnnotationsOfStage(stage); });
        guarded("discarding its raster", [&] { store.rasters().discardRasterOfStage(stage); });
        guarded("clearing its counters", [&] { store.stageStateWriter().setCounters(stage, "{}"); });
        guarded(status == StageStatus::Cancelled ? "marking it Cancelled" : "marking it Failed",
                [&] { store.stageStateWriter().setStatus(stage, status, outcome.c_str()); });
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        injectFault = false;
#endif
    }

    template <class Step> void guarded(const char* what, Step step) noexcept {
        try {
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
            if (injectFault) throw IoError("injected recording fault");
#endif
            step();
        } catch (const std::exception& e) {
            logMessage(LogLevel::Error, "StageRunner: stage \"%s\": %s failed (%s): %s", name.c_str(), what,
                       workspace.path(), e.what());
        } catch (...) {
            logMessage(LogLevel::Error, "StageRunner: stage \"%s\": %s failed (%s)", name.c_str(), what,
                       workspace.path());
        }
    }

    // The outcome text of the exception being handled, a failure of the run: the cause it
    // wraps, else its own text; empty when there is no memory for it. Call only from a
    // handler.
    static std::string failureOutcome() noexcept {
        try {
            std::string text;
            try {
                throw;
            } catch (const ProcessorError& e) {
                text = e.cause()[0] != '\0' ? e.cause() : e.what();
            } catch (const std::exception& e) {
                text = detail::diagnosticText(e);
            } catch (...) {
                text = "an exception of unknown type";
            }
            truncateOutcome(text);
            return text;
        } catch (...) {
            return std::string();
        }
    }

    // The counts of the run as the JSON object stored with a Complete stage: the names and
    // the order of StageRunner's accessors.
    std::string countersJson() const {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        const auto put = [&writer](const char* key, int64_t value) {
            writer.Key(key);
            writer.Int64(value);
        };
        writer.StartObject();
        put("objectsWritten", objects);
        put("edgesAsserted", edges);
        put("derivedEdges", derived);
        put("truncatedObjects", truncated);
        put("droppedPixels", dropped);
        put("removedObjects", removed);
        put("keptWholeObjects", keptWhole);
        put("oversizeObjects", oversize);
        put("mergedObjects", merged);
        put("objectsImported", imported);
        put("labelsRegistered", registered);
        put("featuresSkipped", skipped);
        put("objectsAnnotated", annotated);
        put("objectsSkipped", unannotated);
        writer.EndObject();
        return std::string(buffer.GetString(), buffer.GetSize());
    }

    // The context of an error raised for this stage, with `cause` (may be null).
    ErrorContext contextOf(const char* cause) const {
        ErrorContext context;
        context.stageName = name.c_str();
        context.cause = cause;
        return context;
    }

    // The context of an error built from `original`: this stage, `cause` (causeOf the
    // original, kept alive by the caller), and the operation and tile the original names.
    ErrorContext contextOf(const ProcessorError& original, const std::string& cause) const {
        ErrorContext context = contextOf(cause.c_str());
        if (original.operationName()[0] != '\0') context.operationName = original.operationName();
        context.hasTile = original.hasTile();
        context.tileX = original.tileX();
        context.tileY = original.tileY();
        return context;
    }

    // The original's text as a cause, without the operation and tile it names: the
    // wrapping error's context carries those, and what() would otherwise repeat them.
    static std::string causeOf(const ProcessorError& original) {
        std::string text = original.what();
        const auto erase = [&text](const std::string& piece) {
            const size_t at = text.find(piece);
            if (at != std::string::npos) text.erase(at, piece.size());
        };
        if (original.operationName()[0] != '\0') erase(std::string("; operation: ") + original.operationName());
        if (original.hasTile()) {
            erase("; tile: (" + std::to_string(original.tileX()) + ", " + std::to_string(original.tileY()) + ")");
        }
        return text;
    }

    // Decision 5 and error.hpp's exception stance, applied to the exception being
    // handled; call only from a handler. `outcome` completes "stage \"<name>" into the
    // message, and `cancelled` does for a cancellation. A StageError naming this stage
    // passes through unchanged; one naming another stage (a nested runner's refusal) is
    // wrapped like any ProcessorError.
    [[noreturn]] void rethrowForStage(const char* outcome, const char* cancelled = "\" was cancelled") const {
        const std::string message = "stage \"" + name + outcome;
        try {
            throw;
        } catch (const CancelledError& e) {
            const std::string cause = causeOf(e);
            throw CancelledError(("stage \"" + name + cancelled).c_str(), contextOf(e, cause));
        } catch (const StageError& e) {
            if (name == e.stageName()) throw;
            const std::string cause = causeOf(e);
            throw StageError(message.c_str(), contextOf(e, cause));
        } catch (const ProcessorError& e) {
            const std::string cause = causeOf(e);
            throw StageError(message.c_str(), contextOf(e, cause));
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::ios_base::failure& e) {
            const std::string text = detail::diagnosticText(e);
            throw IoError(message.c_str(), contextOf(text.c_str()));
        } catch (const std::system_error& e) {  // std::filesystem::filesystem_error too
            const std::string text = detail::diagnosticText(e);
            throw IoError(message.c_str(), contextOf(text.c_str()));
        } catch (const std::exception& e) {
            const std::string text = detail::diagnosticText(e);
            throw InternalError(message.c_str(), contextOf(text.c_str()));
        } catch (...) {
            throw InternalError((message + " with an exception of unknown type").c_str(), contextOf(nullptr));
        }
    }

    // A stage may read the raster it writes (readsRaster and writesRaster naming one
    // raster). prepare() opened that raster's prior file, which a re-run must neither read
    // (UR-STG-6: the re-run would see its own earlier output) nor hold open while the
    // discard deletes it (Windows). So on a re-run each such source is unbound and
    // dropped before the discards, and re-acquired after them, reading the raster as it
    // now is, unpopulated. Rebinding resets the plan; runInto() validates again.
    template <class Each> void forEachSelfRead(const Prepared& prepared, Each each) const {
        const StageDefinition& definition = *prepared.definition;
        if (!definition.writesAnyRaster()) return;
        const size_t base = static_cast<size_t>(definition.rasterLayerCount());
        for (int32_t i = 0; i < definition.readRasterCount(); ++i) {
            if (definition.readRasterAt(i) == definition.writtenRaster()) {
                each(definition.readRasterBindingAt(i), base + static_cast<size_t>(i));
            }
        }
    }

    void releaseSelfReads(Prepared& prepared) const {
        forEachSelfRead(prepared, [&prepared](const char* binding, size_t index) {
            prepared.pipeline->auxiliaryRaster(binding, nullptr);
            prepared.sources[index].reset();
        });
    }

    void rebindSelfReads(Prepared& prepared) const {
        forEachSelfRead(prepared, [&prepared](const char* binding, size_t index) {
            prepared.sources[index] = prepared.store->rasters().sourceFor(prepared.definition->writtenRaster());
            prepared.pipeline->auxiliaryRaster(binding, prepared.sources[index].get());
        });
    }

    // The run of a stage with a pipeline: its writers wired as the sinks, the tiles, the
    // flushes and the counts. `rasterWriter` is the caller's, whose failure path abandons it.
    void runTiles(Prepared& prepared, RasterWriterPtr& rasterWriter) {
        const StageDefinition& definition = *prepared.definition;
        Store& store = *prepared.store;
        LayerRegistry& layers = workspace.layers();
        Pipeline& pipeline = *prepared.pipeline;

        // The object, edge and annotation writers write nothing until given something.
        // The raster writer creates the raster's directory, so it is obtained here,
        // after the discards, and not at the gate.
        const ObjectWriterPtr sink = store.objects().writerForStage(stage);
        const EdgeWriterPtr edgeWriter = store.edges().writerForStage(stage);
        const AnnotationWriterPtr notes = store.annotations().writerForStage(stage);
        if (definition.writesAnyRaster()) {
            rasterWriter = store.rasters().writerForStage(stage, definition.writtenRaster());
        }
        pipeline.edgeSink(edgeWriter.get()).annotationSink(notes.get());
        if (rasterWriter) pipeline.rasterSink(rasterWriter.get());

        pipeline.runInto(*sink, progress, cancel);
        // A cancellation the pipeline finished too late to see still cancels the stage.
        cancel.throwIfCancelled();

        sink->flush();  // endpoints first
        edgeWriter->flush();  // then the edges naming them
        notes->flush();  // then the annotations naming them
        if (rasterWriter) rasterWriter->flush();  // the raster is published last
        objects = sink->emittedCount();
        edges = edgeWriter->assertedCount();
        derived = pipeline.provenanceEdgeCount();
        truncated = pipeline.truncatedObjectCount();
        dropped = pipeline.droppedPixelCount();
        removed = pipeline.removedObjectCount();
        keptWhole = pipeline.keptWholeObjectCount();
        oversize = pipeline.oversizeObjectCount();
        merged = pipeline.mergedObjectCount();

        for (int32_t i = 0; i < definition.writtenLayerCount(); ++i) {
            layers.recordAnalysisLevel(definition.writtenLayerAt(i), pipeline.analysisLevel());
        }
    }

    // The run of a stage importing GeoJSON. The layer keeps its analysis level: imported
    // geometry is at level 0, the least there is. The file's own provenance record is not
    // stored: it may describe another slide (ImportResult::sourceProvenance()).
    void runImport(const Prepared& prepared) {
        const StageDefinition& definition = *prepared.definition;
        Store& store = *prepared.store;
        ImportPolicyScope policy(store.vocabulary(), definition.importPolicyValue(), name);
        GeoJsonImporter importer(store, definition.writtenLayerAt(0), stage);
        const ImportResult result = importer.import(definition.importPath(), progress, cancel);
        // A cancellation the importer finished too late to see still cancels the stage.
        cancel.throwIfCancelled();
        policy.restore();
        objects = result.objectsImported();
        imported = result.objectsImported();
        registered = result.labelsRegistered();
        skipped = result.featuresSkipped();
    }

    // The run of an object stage: its rule prepared once, then applied to each selected object
    // on this thread. The stage's own annotations and edges stay invisible until it is Complete,
    // so the batches the writers commit on the way do not change what the cursor or the rule sees.
    // `rasterWriter` is the caller's, whose failure path abandons it.
    void runObjects(const Prepared& prepared, RasterWriterPtr& rasterWriter) {
        Store& store = *prepared.store;
        detail::StageRuleContext& context = *prepared.context;
        ObjectRule& rule = *prepared.rule;
        const ObjectQuery selection =
            ObjectQuery(prepared.definition->selection()).visibility(StageVisibility::CompletedOnly);
        const EdgeWriterPtr edgeWriter = store.edges().writerForStage(stage);
        const EdgeBindingScope binding(context, edgeWriter);
        if (prepared.definition->writesAnyRaster()) {  // after the discards, as in runTiles()
            rasterWriter = store.rasters().writerForStage(stage, prepared.definition->writtenRaster());
        }
        const RasterBindingScope rasterBinding(context, rasterWriter.get());
        rule.prepare(context, selection);

        const AnnotationWriterPtr notes = store.annotations().writerForStage(stage);
        const int64_t batch = notes->batchSizeAnnotations();
        const int64_t total = store.objects().count(selection);
        const auto report = [&](int64_t visited) {
            if (progress != nullptr) {
                const double fraction =
                    visited < total ? static_cast<double>(visited) / static_cast<double>(total) : 1.0;
                progress->onProgress(name.c_str(), fraction, visited, total);
            }
            cancel.throwIfCancelled();
        };
        const CursorPtr cursor = store.objects().query(selection);
        int64_t visited = 0;
        while (cursor->next()) {
            ++(rule.apply(context.view(cursor->current()), *notes) ? annotated : unannotated);
            if (++visited % batch == 0 && visited < total) report(visited);
        }
        report(visited);
        rule.finish(context);
        // A cancellation the rule finished too late to see still cancels the stage.
        cancel.throwIfCancelled();
        notes->flush();
        edgeWriter->flush();
        if (rasterWriter) rasterWriter->flush();  // the raster is published last
        edges = edgeWriter->assertedCount();
        registered = context.labels().registeredCount();
    }

    // The run of a stage importing a label mask: its pipeline as any other's, then the labels
    // its values map to. The labels are resolved first, before the mask is traced; one Strict
    // refuses has already refused the run (prepareMaskImport()).
    void runMaskImport(Prepared& prepared, RasterWriterPtr& rasterWriter) {
        const StageDefinition& definition = *prepared.definition;
        Store& store = *prepared.store;
        int64_t added = 0;
        const std::vector<LabelId> labels = resolveMaskLabels(store, definition, added);
        runTiles(prepared, rasterWriter);
        assertMaskLabels(store, definition, labels);
        imported = objects;
        registered = added;
        skipped = truncated;
    }

    // Under ImportPolicy::Strict, refuses the first labelValue() of the definition whose name
    // the vocabulary lacks. The stage's own policy decides; the vocabulary's stored one is not
    // consulted. Registers nothing.
    static void checkMaskLabels(const Store& store, const StageDefinition& definition) {
        if (definition.importPolicyValue() != ImportPolicy::Strict) return;
        for (int32_t i = 0; i < definition.labelValueCount(); ++i) {
            const char* labelName = definition.labelNameAt(i);
            LabelId label;
            if (store.vocabulary().find(labelName, label)) continue;
            const std::string message = "the label '" + std::string(labelName) + "' of mask value " +
                                        std::to_string(definition.labelValueAt(i)) +
                                        " is not in the vocabulary (import policy Strict)";
            throw InvalidArgumentError(detail::withPath(message, definition.importPath()).c_str());
        }
    }

    // The label of each labelValue() of the definition, in order. One the vocabulary lacks is
    // refused under Strict (checkMaskLabels()) and otherwise registered, counted in `added`.
    static std::vector<LabelId> resolveMaskLabels(Store& store, const StageDefinition& definition, int64_t& added) {
        checkMaskLabels(store, definition);
        std::vector<LabelId> labels;
        for (int32_t i = 0; i < definition.labelValueCount(); ++i) {
            const char* labelName = definition.labelNameAt(i);
            LabelId label;
            if (!store.vocabulary().find(labelName, label)) {
                bool isNew = false;
                label = detail::registerImportedLabel(store, "StageRunner::run", labelName, isNew);
                if (isNew) ++added;
            }
            labels.push_back(label);
        }
        return labels;
    }

    // Asserts labels[i] on every object of this stage whose mask value is labelValueAt(i).
    // The objects are committed, but their stage is still Running.
    void assertMaskLabels(Store& store, const StageDefinition& definition, const std::vector<LabelId>& labels) const {
        const AnnotationWriterPtr notes = store.annotations().writerForStage(stage);
        for (size_t i = 0; i < labels.size(); ++i) {
            const double value = static_cast<double>(definition.labelValueAt(static_cast<int32_t>(i)));
            const CursorPtr cursor = store.objects().query(ObjectQuery()
                                                               .layer(definition.writtenLayerAt(0))
                                                               .stage(stage)
                                                               .measurementAtLeast(kMaskValue, value)
                                                               .measurementAtMost(kMaskValue, value)
                                                               .visibility(StageVisibility::IncludeInFlight));
            while (cursor->next()) {
                cancel.throwIfCancelled();
                notes->assertLabel(cursor->current().id(), labels[i]);
            }
        }
        cancel.throwIfCancelled();
        notes->flush();
    }

    // Everything after prepare(): the run proper, §4.4's listing from the re-run
    // preparation on. All of it is inside the guarded region, so any failure records
    // Failed, or Cancelled for a cancellation.
    void execute(Prepared& prepared) {
        StageRegistry& registry = workspace.stages();
        const StageDefinition& definition = *prepared.definition;
        const StorePtr& store = prepared.store;
        resetCounters();
        // How a failure and a cancellation complete "stage \"<name>": an import names its file.
        std::string failure = "\" failed";
        std::string cancelled = "\" was cancelled";
        if (definition.hasImport()) {
            failure = detail::withPath(failure + " importing its file", definition.importPath());
            cancelled = detail::withPath(cancelled + " importing its file", definition.importPath());
        }
        RasterWriterPtr rasterWriter;  // outside the try: the failure path abandons it
        try {
            // Decision 3's order: dependents stale, then Running, then the discards, so a
            // crash between any two steps never leaves the stage Complete with part of its
            // output gone, nor its dependents looking current. Step 1 marks every stage the
            // staleness graph reaches from this one (SDS 04 4.5), whatever this run's outcome.
            if (rerun) registry.markAffectedStale(stage);
            markRunning(*store);
            if (rerun) {
                releaseSelfReads(prepared);  // first: an open source would keep the file
                discardPriorOutput(*store);
                rebindSelfReads(prepared);
            }

            if (definition.hasImport() && definition.importKind() == ImportKind::LabelMask) {
                runMaskImport(prepared, rasterWriter);
            } else if (definition.hasImport()) {
                runImport(prepared);
            } else if (definition.hasObjectRule()) {
                runObjects(prepared, rasterWriter);
            } else {
                runTiles(prepared, rasterWriter);
            }
            markComplete(*store);
            registry.clearStale(stage);
        } catch (const CancelledError&) {
            recordFailure(*store, rasterWriter, StageStatus::Cancelled, "cancelled");
            rethrowForStage(failure.c_str(), cancelled.c_str());
        } catch (...) {
            recordFailure(*store, rasterWriter, StageStatus::Failed, failureOutcome());
            rethrowForStage(failure.c_str());
        }
    }

    Workspace& workspace;
    const StageId stage;
    std::string name;
    ProgressObserver* progress = nullptr;
    CancellationToken cancel;
    bool rerun = false;
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
    bool injectFault = false;  ///< Test seam: the current recording's steps all throw.
#endif
    int64_t objects = 0;
    int64_t edges = 0;
    int64_t derived = 0;
    int64_t truncated = 0;
    int64_t dropped = 0;
    int64_t removed = 0;
    int64_t keptWhole = 0;
    int64_t oversize = 0;
    int64_t merged = 0;
    int64_t imported = 0;
    int64_t registered = 0;
    int64_t skipped = 0;
    int64_t annotated = 0;
    int64_t unannotated = 0;
};

StageRunner::StageRunner(Workspace& workspace, StageId stage) : impl_(std::make_unique<Impl>(workspace, stage)) {}

StageRunner::~StageRunner() = default;

StageRunner& StageRunner::progress(ProgressObserver* observer) noexcept {
    impl_->progress = observer;
    return *this;
}

StageRunner& StageRunner::cancellation(const CancellationToken& token) noexcept {
    impl_->cancel = token;
    return *this;
}

void StageRunner::run() {
    // Decision 2, decided first so that a refused run answers for its own start too.
    try {
        impl_->noteStatus();
    } catch (...) {
        impl_->rethrowForStage("\" cannot run");
    }
    // Read-only needs no slot; the rest of the gate runs under the slot, so a racing
    // re-run of a dependency cannot slip between the dependency check and the run.
    impl_->checkWritable();
    const detail::RunSlot slot(impl_->workspace, impl_->name.c_str());
    impl_->gate();
    Impl::Prepared prepared = impl_->prepare();
    impl_->execute(prepared);
}

bool StageRunner::isRerun() const noexcept { return impl_->rerun; }

int64_t StageRunner::objectsWritten() const noexcept { return impl_->objects; }

int64_t StageRunner::edgesAsserted() const noexcept { return impl_->edges; }

int64_t StageRunner::derivedEdges() const noexcept { return impl_->derived; }

int64_t StageRunner::truncatedObjects() const noexcept { return impl_->truncated; }

int64_t StageRunner::droppedPixels() const noexcept { return impl_->dropped; }

int64_t StageRunner::removedObjects() const noexcept { return impl_->removed; }

int64_t StageRunner::keptWholeObjects() const noexcept { return impl_->keptWhole; }

int64_t StageRunner::oversizeObjects() const noexcept { return impl_->oversize; }

int64_t StageRunner::mergedObjects() const noexcept { return impl_->merged; }

int64_t StageRunner::objectsImported() const noexcept { return impl_->imported; }

int64_t StageRunner::labelsRegistered() const noexcept { return impl_->registered; }

int64_t StageRunner::featuresSkipped() const noexcept { return impl_->skipped; }

int64_t StageRunner::objectsAnnotated() const noexcept { return impl_->annotated; }

int64_t StageRunner::objectsSkipped() const noexcept { return impl_->unannotated; }

} // namespace slideio::processor
