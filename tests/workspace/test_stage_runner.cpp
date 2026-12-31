// Requirements: UR-STG-3, UR-STG-5, UR-STG-6, UR-STG-7, UR-STG-8, UR-STG-10, UR-STG-11, UR-EXE-1, UR-EXE-4, UR-EXE-5, UR-EXE-10, UR-SEG-11
#include "common/raw_sqlite.hpp"
#include "pipeline/test_support/executor_support.hpp"
#include "pipeline/test_support/test_operations.hpp"
#include "storage/raster_test_util.hpp"
#include "workspace/support/aux_probe.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/log.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/pipeline/tile_grid.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/event_journal.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/staleness_graph.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <workspace/detail/run_fault.hpp>

#include <gtest/gtest.h>
#include <rapidjson/document.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;
using testing_support::writeBlobSlide;
using testing_support::writeEdgeBlobSlide;
using testing_support::writeHalfBlobSlide;

namespace fs = std::filesystem;

namespace {

// The chain that finds the nine discs of a blob slide: grey, dark pixels foreground,
// connected components.
PipelineSpec blobChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

StageDefinition blobStage(const char* name, LayerId layer) {
    StageDefinition def(name);
    def.writesLayer(layer).pipeline(blobChain());
    return def;
}

// Which 600 x 600 slide a Fixture writes.
enum class SlideKind { Blobs, HalfBlobs, Edge, EdgeTruncation, Strip };

// A 600 x 600 blob slide in a workspace with the layers the tests name.
struct Fixture {
    explicit Fixture(SlideKind kind = SlideKind::Blobs, int32_t levels = 1,
                     const Configuration& config = Configuration::defaults()) {
        fs::create_directories(dir.path());
        // A pyramid needs the SVS driver, which the extension selects.
        const fs::path file = dir.path() / (levels > 1 ? "slide.svs" : "slide.tif");
        fs::path slide;
        switch (kind) {
        case SlideKind::Blobs: slide = writeBlobSlide(file, 600, 600, levels); break;
        case SlideKind::HalfBlobs: slide = writeHalfBlobSlide(file, 600, 600); break;
        case SlideKind::Edge: slide = writeEdgeBlobSlide(file, 600, 600, levels); break;
        case SlideKind::EdgeTruncation:
            slide = writeEdgeBlobSlide(file, 600, 600, levels, testing_support::kEdgeXTruncation);
            break;
        case SlideKind::Strip: slide = testing_support::writeStripSlide(file, 600, 600); break;
        }
        workspacePath = (dir.path() / "ws").u8string();
        workspace = Workspace::create(workspacePath.c_str(), slide.u8string().c_str(), 0, config);
        LayerLifecycle& l = workspace->layerLifecycle();
        tissue = l.declareSemantic("tissue", workspace->layers().pixelLayer());
        background = l.declareSemantic("background", workspace->layers().pixelLayer());
        nuclei = l.declareSemantic("nuclei", tissue);
        cells = l.declareSemantic("cells", tissue);
    }
    ~Fixture() { workspace->close(); }

    StageRegistry& stages() { return workspace->stages(); }
    int64_t objectsOf(LayerId layer) { return workspace->store()->objects().count(ObjectQuery().layer(layer)); }

    TempDirectory dir;
    std::string workspacePath;
    WorkspacePtr workspace;
    LayerId tissue, background, nuclei, cells;
};

// The level-0 bounding boxes of the objects of a layer.
std::vector<Rect64> boundsOf(Fixture& f, LayerId layer) {
    std::vector<Rect64> bounds;
    const CursorPtr cursor = f.workspace->store()->objects().query(ObjectQuery().layer(layer));
    while (cursor->next()) bounds.push_back(cursor->current().boundingBox());
    return bounds;
}

// The grey, threshold and connected-components chain with `targetLayer` set on the last
// operation when it is not null.
PipelineSpec chainFor(double threshold, const char* direction, const char* targetLayer) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", threshold).setString("direction", direction));
    OperationParameters components;
    if (targetLayer != nullptr) components.setString("targetLayer", targetLayer);
    spec.operation("segment.connected_components", components);
    return spec;
}

// Runs the runner and returns the message of the StageError it throws; empty when none.
std::string messageOf(StageRunner& runner, std::string* stageName = nullptr) {
    try {
        runner.run();
    } catch (const StageError& e) {
        if (stageName != nullptr && e.stageName() != nullptr) *stageName = e.stageName();
        return e.what();
    }
    return std::string();
}

// The StageDiscarded events the journal holds for a stage.
int64_t discardEventsOf(Fixture& f, StageId stage) {
    int64_t count = 0;
    const EventCursorPtr cursor = f.workspace->store()->events().subscribe(EventJournal::kFromBeginning);
    while (cursor->next(0)) {
        if (cursor->current().kind() == EventKind::StageDiscarded && cursor->current().stage() == stage) ++count;
    }
    return count;
}

class RecordingObserver : public ProgressObserver {
public:
    void onProgress(const char* stageName, double, int64_t, int64_t) override {
        std::lock_guard<std::mutex> guard(mutex_);
        names_.push_back(stageName == nullptr ? "" : stageName);
    }
    std::vector<std::string> names() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return names_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::string> names_;
};

// Calls another runner's run() from inside its first progress report and keeps what that
// call threw.
class NestedRunObserver : public ProgressObserver {
public:
    explicit NestedRunObserver(StageRunner& inner) : inner_(inner) {}
    void onProgress(const char*, double, int64_t, int64_t) override {
        if (called_.exchange(true)) return;
        try {
            inner_.run();
        } catch (const StageError& e) {
            message_ = e.what();
            if (e.stageName() != nullptr) stageName_ = e.stageName();
        }
    }
    bool called() const { return called_.load(); }
    const std::string& message() const { return message_; }
    const std::string& stageName() const { return stageName_; }

private:
    StageRunner& inner_;
    std::atomic<bool> called_{false};
    std::string message_;
    std::string stageName_;
};

} // namespace

TEST(StageRunner, FirstRunWritesObjectsAndCompletes) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageRunner runner(*f.workspace, id);
    EXPECT_FALSE(runner.isRerun());
    EXPECT_EQ(runner.objectsWritten(), 0);
    EXPECT_EQ(runner.edgesAsserted(), 0);
    runner.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_GT(f.stages().completedAtUnixMs(id), 0);
    EXPECT_FALSE(runner.isRerun());
    EXPECT_EQ(runner.objectsWritten(), 9);
    EXPECT_EQ(runner.edgesAsserted(), 0);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
    EXPECT_FALSE(f.stages().isStale(id));
}

TEST(StageRunner, AnalysisLevelRecordedOnSuccess) {
    Fixture f;
    const StageDefinition def = blobStage("nuclei", f.nuclei);
    const StageId id = f.stages().declare(def);
    StageRunner(*f.workspace, id).run();

    // The level the pipeline picks for this chain, which holds no whole-level operation.
    Pipeline p(f.workspace->scene(), f.workspace->scratchConfiguration(), def.pipeline());
    p.bindLayer("nuclei", f.nuclei);
    p.validate();
    EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.nuclei), p.analysisLevel());
    EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.nuclei), 0);
}

TEST(StageRunner, ProgressNamesTheStage) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    RecordingObserver observer;
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer);
    runner.run();
    const std::vector<std::string> names = observer.names();
    ASSERT_FALSE(names.empty());
    for (const std::string& name : names) EXPECT_EQ(name, "nuclei");
}

TEST(StageRunner, BlockedByIncompleteDependency) {
    Fixture f;
    f.stages().declare(blobStage("background", f.tissue));
    StageDefinition def = blobStage("nuclei", f.nuclei);
    def.restrictToLayer(f.tissue);
    const StageId nuclei = f.stages().declare(def);
    StageRunner runner(*f.workspace, nuclei);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("nuclei"), std::string::npos) << message;
    EXPECT_NE(message.find("background"), std::string::npos) << message;
    EXPECT_EQ(stageName, "nuclei");
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
}

TEST(StageRunner, BlockedByStaleDependency) {
    Fixture f;
    const StageId background = f.stages().declare(blobStage("background", f.tissue));
    StageDefinition def = blobStage("nuclei", f.nuclei);
    def.dependsOn("background");
    const StageId nuclei = f.stages().declare(def);
    StageRunner(*f.workspace, background).run();
    f.stages().markStale(background);
    StageRunner runner(*f.workspace, nuclei);
    const std::string message = messageOf(runner);
    EXPECT_NE(message.find("background"), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Pending);

    // isRerun() is decided at the start of each run(), a refused one included.
    StageRunner early(*f.workspace, nuclei);
    EXPECT_FALSE(early.isRerun());
    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    f.stages().markStale(background);
    EXPECT_NE(messageOf(early).find("background"), std::string::npos);
    EXPECT_TRUE(early.isRerun()) << "the refused run started from Complete";
}

TEST(StageRunner, UnresolvedDependencyIsRefusedAtTheGate) {
    Fixture f;
    StageDefinition def = blobStage("nuclei", f.nuclei);
    def.dependsOn("a");
    const StageId nuclei = f.stages().declare(def);
    StageRunner runner(*f.workspace, nuclei);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("\"a\""), std::string::npos) << message;
    EXPECT_NE(message.find("nuclei"), std::string::npos) << message;
    EXPECT_EQ(stageName, "nuclei");
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);

    // Once the named stage is declared and complete, the stage runs.
    const StageId a = f.stages().declare(blobStage("a", f.tissue));
    StageRunner(*f.workspace, a).run();
    StageRunner(*f.workspace, nuclei).run();
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Complete);
}

TEST(StageRunner, UnreadableStageIsRefused) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    f.workspace->store()->stageStateWriter().setConfiguration(id, "this is not a record");
    f.workspace->close();

    WorkspacePtr ws = Workspace::open(f.workspacePath.c_str(), Configuration::defaults());
    StageRunner runner(*ws, id);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("nuclei"), std::string::npos) << message;
    EXPECT_EQ(stageName, "nuclei");
    EXPECT_EQ(ws->stages().status(id), StageStatus::Pending);
    ws->close();
}

TEST(StageRunner, ReadOnlyWorkspaceCannotRun) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    WorkspacePtr ro = Workspace::openReadOnly(f.workspacePath.c_str(), Configuration::defaults());
    StageRunner runner(*ro, id);
    EXPECT_THROW(runner.run(), IoError);
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(ro->stages().status(id), StageStatus::Pending);
    ro->close();
}

TEST(StageRunner, OneRunnerPerWorkspace) {
    Fixture f;
    const StageId first = f.stages().declare(blobStage("first", f.nuclei));
    const StageId second = f.stages().declare(blobStage("second", f.background));
    StageRunner inner(*f.workspace, second);
    NestedRunObserver observer(inner);
    StageRunner outer(*f.workspace, first);
    outer.progress(&observer);
    outer.run();

    EXPECT_TRUE(observer.called());
    EXPECT_EQ(observer.stageName(), "second");
    EXPECT_NE(observer.message().find("second"), std::string::npos) << observer.message();
    EXPECT_EQ(f.stages().status(first), StageStatus::Complete);
    EXPECT_EQ(f.stages().status(second), StageStatus::Pending);

    // The slot is free again once the first run is over.
    inner.run();
    EXPECT_EQ(f.stages().status(second), StageStatus::Complete);
}

TEST(StageRunner, UnknownStageIsInvalidArgument) {
    Fixture f;
    f.stages().declare(blobStage("nuclei", f.nuclei));
    EXPECT_THROW(StageRunner(*f.workspace, StageId(99)), InvalidArgumentError);
    EXPECT_THROW(StageRunner(*f.workspace, StageId()), InvalidArgumentError);
}

TEST(StageRunner, TargetLayerNotDeclaredIsStageError) {
    Fixture f;
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).pipeline(chainFor(128.0, "Below", "cells"));
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("nuclei"), std::string::npos) << message;
    EXPECT_NE(message.find("segment.connected_components"), std::string::npos) << message;
    EXPECT_NE(message.find("cells"), std::string::npos) << message;
    EXPECT_EQ(stageName, "nuclei");
    // Refused at the gate: nothing was written, not even Running.
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(f.objectsOf(f.cells), 0);
    EXPECT_EQ(discardEventsOf(f, id), 0);
}

TEST(StageRunner, MissingTargetWithTwoLayersIsStageError) {
    Fixture f;
    StageDefinition def("both");
    def.writesLayer(f.cells).writesLayer(f.nuclei).pipeline(chainFor(128.0, "Below", nullptr));
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("both"), std::string::npos) << message;
    EXPECT_NE(message.find("segment.connected_components"), std::string::npos) << message;
    EXPECT_EQ(stageName, "both");
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.nuclei) + f.objectsOf(f.cells), 0);
    EXPECT_EQ(discardEventsOf(f, id), 0);
}

TEST(StageRunner, MissingTargetWithNoLayerIsStageError) {
    Fixture f;
    StageDefinition def("nowhere");
    def.pipeline(chainFor(128.0, "Below", nullptr));
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_NE(message.find("nowhere"), std::string::npos) << message;
    EXPECT_NE(message.find("segment.connected_components"), std::string::npos) << message;
    EXPECT_EQ(stageName, "nowhere");
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(discardEventsOf(f, id), 0);
}

TEST(StageRunner, EmptyTargetLayerCountsAsAbsent) {
    Fixture f;
    StageDefinition def("both");
    def.writesLayer(f.cells).writesLayer(f.nuclei).pipeline(chainFor(128.0, "Below", ""));
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    const std::string message = messageOf(runner);
    // The pipeline's refusal, raised by the runner at the gate: it names the stage.
    EXPECT_NE(message.find("stage \"both\""), std::string::npos) << message;
    EXPECT_NE(message.find("segment.connected_components"), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(discardEventsOf(f, id), 0);

    // With one written layer the empty name resolves to it.
    StageDefinition one("one");
    one.writesLayer(f.nuclei).pipeline(chainFor(128.0, "Below", ""));
    const StageId oneId = f.stages().declare(one);
    StageRunner(*f.workspace, oneId).run();
    EXPECT_EQ(f.stages().status(oneId), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
}

TEST(StageRunner, TwoLayersEachNamedRun) {
    Fixture f;
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters().setString("targetLayer", "cells"));
    spec.operation("segment.connected_components", OperationParameters().setString("targetLayer", "nuclei"));
    StageDefinition def("both");
    def.writesLayer(f.cells).writesLayer(f.nuclei).pipeline(spec);
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.cells), 9);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
    EXPECT_EQ(runner.objectsWritten(), 18);
}

TEST(StageRunner, RasterOnlyStageMayDeclareNoLayer) {
    Fixture f;
    PipelineSpec spec;
    spec.operation("pixel.gaussian_blur", OperationParameters());
    StageDefinition def("blur");
    def.pipeline(spec);
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsWritten(), 0);
}

TEST(StageRunner, RestrictionKeepsObjectsInsideTheLayer) {
    Fixture f(SlideKind::HalfBlobs);

    // The left half of the slide as one object (its discs are holes, so extractHoles is off).
    PipelineSpec halfSpec;
    halfSpec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    halfSpec.operation("pixel.threshold_fixed",
                       OperationParameters().setDouble("value", 230.0).setString("direction", "Above"));
    halfSpec.operation("segment.connected_components", OperationParameters().setBool("extractHoles", false));
    StageDefinition half("half");
    half.writesLayer(f.background).pipeline(halfSpec);
    const StageId halfId = f.stages().declare(half);

    // Control: with no restriction, all six discs are found.
    StageDefinition control("control");
    control.writesLayer(f.cells).pipeline(chainFor(128.0, "Below", nullptr));
    StageRunner(*f.workspace, f.stages().declare(control)).run();
    EXPECT_EQ(f.objectsOf(f.cells), 6);

    StageRunner(*f.workspace, halfId).run();
    ASSERT_EQ(f.objectsOf(f.background), 1);

    StageDefinition restricted("nuclei");
    restricted.writesLayer(f.nuclei).restrictToLayer(f.background).pipeline(chainFor(128.0, "Below", nullptr));
    const StageId id = f.stages().declare(restricted);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsWritten(), 3);
    const std::vector<Rect64> bounds = boundsOf(f, f.nuclei);
    const std::vector<Rect64> region = boundsOf(f, f.background);
    ASSERT_EQ(bounds.size(), 3u);
    ASSERT_EQ(region.size(), 1u);
    for (const Rect64& box : bounds) {
        // Each object is one of the three left discs: its centre is in the white half, and
        // inside the layer's bounds.
        const int64_t cx = box.x + box.width / 2;
        EXPECT_GE(box.x, 0);
        EXPECT_EQ(cx, 100) << "an object that is not a left disc";
        EXPECT_GE(cx, region[0].x);
        EXPECT_LT(cx, region[0].right());
    }
}

TEST(StageRunner, RestrictionToCoarseLayerIsOneSided) {
    Fixture f(SlideKind::Edge, 3);

    // The background layer is the white region, found at level 2: its edge, at 290, is
    // rounded out to the level-2 pixel grid.
    PipelineSpec coarse;
    coarse.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    coarse.operation("pixel.threshold_fixed",
                     OperationParameters().setDouble("value", 230.0).setString("direction", "Above"));
    coarse.operation("segment.connected_components", OperationParameters().setBool("extractHoles", false));
    coarse.analysisLevel(2);
    StageDefinition bg("background");
    bg.writesLayer(f.background).pipeline(coarse);
    StageRunner(*f.workspace, f.stages().declare(bg)).run();
    const int32_t level = f.workspace->layers().coarsestAnalysisLevel(f.background);
    ASSERT_EQ(level, 2);
    const std::vector<Rect64> background = boundsOf(f, f.background);
    ASSERT_EQ(background.size(), 1u);
    const Rect64 region = background[0];
    EXPECT_GT(region.right(), testing_support::kEdgeX) << "the coarse region should reach past the true edge";

    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).restrictToLayer(f.background).pipeline(chainFor(128.0, "Below", nullptr));
    const StageId id = f.stages().declare(def);
    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);

    // Discs A, B, C, D of writeEdgeBlobSlide, by their level-0 centres.
    const double halfStep = LevelSelector(f.workspace->scene()).scaleOfLevel(level) / 2.0;
    const int64_t centreA = testing_support::kEdgeX - 25;
    const int64_t centreB = testing_support::kEdgeX + 60;
    const int64_t centreD = testing_support::kEdgeX + 3;
    // B lies wholly outside the region dilated by the half-step, A and C have their centres inside.
    ASSERT_GT(static_cast<double>(centreB - 20), static_cast<double>(region.right()) + halfStep);
    ASSERT_LT(centreA, region.right());
    // D sits in the dilation band: outside the undilated region, within the half-step of it.
    ASSERT_GT(centreD, region.right());
    ASSERT_LE(static_cast<double>(centreD), static_cast<double>(region.right()) + halfStep);

    const std::vector<Rect64> nuclei = boundsOf(f, f.nuclei);
    bool foundA = false, foundB = false, foundC = false, foundD = false;
    for (const Rect64& box : nuclei) {
        const int64_t cx = box.x + box.width / 2;
        const int64_t cy = box.y + box.height / 2;
        foundA = foundA || (cx == centreA && cy == 150);
        foundB = foundB || cx == centreB;
        foundC = foundC || (cx == 100 && cy == 450);
        foundD = foundD || (cx == centreD && cy == 300);
        // No object lies outside the dilated region (by its centre: the anchor decides).
        EXPECT_LE(static_cast<double>(cx), static_cast<double>(region.right()) + halfStep);
    }
    EXPECT_TRUE(foundA) << "the disc 25 px inside the edge was missed";
    EXPECT_TRUE(foundC) << "the disc inside the region was missed";
    EXPECT_TRUE(foundD) << "the disc in the dilation band was missed";
    EXPECT_FALSE(foundB) << "the disc outside the dilated region was found";
    EXPECT_EQ(nuclei.size(), 3u);
}

// Reproduces the defect fixed by the restricted-truncation plan: a tile holding no mask pixel
// was skipped and the seam merger closed the component without that tile's fragments, so
// the partial object was admitted by its anchor. Disc D of the edge-blob slide, with the edge
// at kEdgeXTruncation, spans 285 to 325 across the tile seam at 320; the tile beyond holds no
// pixel of the dilated mask. D must be stored whole, 41 px wide, the skipped tile having been
// evaluated on demand.
TEST(StageRunner, RestrictedObjectCrossingIntoASkippedTileIsNotTruncated) {
    Fixture f(SlideKind::EdgeTruncation, 3);
    const int64_t edgeX = testing_support::kEdgeXTruncation;

    // The background layer is the white region, found at level 2.
    PipelineSpec coarse;
    coarse.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    coarse.operation("pixel.threshold_fixed",
                     OperationParameters().setDouble("value", 230.0).setString("direction", "Above"));
    coarse.operation("segment.connected_components", OperationParameters().setBool("extractHoles", false));
    coarse.analysisLevel(2);
    StageDefinition bg("background");
    bg.writesLayer(f.background).pipeline(coarse);
    StageRunner(*f.workspace, f.stages().declare(bg)).run();
    const int32_t level = f.workspace->layers().coarsestAnalysisLevel(f.background);
    ASSERT_EQ(level, 2);
    const std::vector<Rect64> background = boundsOf(f, f.background);
    ASSERT_EQ(background.size(), 1u);
    const double halfStep = LevelSelector(f.workspace->scene()).scaleOfLevel(level) / 2.0;
    // The geometry the reproducer relies on: D's centre is in the dilated region, and the
    // dilated region ends before the tile seam at 320 that D crosses.
    const int64_t centreD = edgeX + 3;
    ASSERT_LE(static_cast<double>(centreD), static_cast<double>(background[0].right()) + halfStep);
    ASSERT_LT(static_cast<double>(background[0].right()) + halfStep, 320.0);
    ASSERT_GT(centreD + 20, 320);

    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).restrictToLayer(f.background).pipeline(chainFor(128.0, "Below", nullptr));
    const StageId id = f.stages().declare(def);
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.stages().status(id), StageStatus::Complete);

    // D is found (its anchor is in the mask) and must be whole: 2 x 20 + 1 px wide and high.
    bool foundD = false;
    for (const Rect64& box : boundsOf(f, f.nuclei)) {
        if (box.y > 300 || box.bottom() <= 300 || box.x > centreD || box.right() <= centreD) continue;
        foundD = true;
        EXPECT_EQ(box.x, centreD - 20) << "disc D's left edge";
        EXPECT_EQ(box.width, 41) << "disc D is truncated at the tile seam x = 320 (its box spans x " << box.x
                                 << " to " << box.right() << ")";
        EXPECT_EQ(box.height, 41) << "disc D's height";
    }
    EXPECT_TRUE(foundD) << "disc D, whose anchor is in the dilated region, was not found";
}

// A level-0 restriction layer is not dilated: its edges are exact. The top-left disc's anchor
// is the pixel (100, 80), its topmost row. A ring's edge on a pixel line marks nothing beyond
// it, so a rectangle with lower edge y = 80 covers rows 40 to 79, and y = 81 covers 40 to 80.
TEST(StageRunner, LevelZeroRestrictionAdmitsExactlyTheAnchorsInside) {
    Fixture f;
    const fs::path file = f.dir.path() / "regions.geojson";
    const auto writeRegion = [&](int64_t bottom) {
        const std::string y1 = std::to_string(bottom);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << R"({"type":"FeatureCollection","features":[{"type":"Feature","geometry":{"type":"Polygon",)"
            << R"("coordinates":[[[60,40],[140,40],[140,)" << y1 << "],[60," << y1
            << R"(],[60,40]]]},"properties":{}}]})";
    };
    const std::string path = file.u8string();
    StageDefinition import("regions");
    import.writesLayer(f.background).importsFile(ImportKind::GeoJson, path.c_str()).importPolicy(ImportPolicy::Strict);
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).restrictToLayer(f.background).pipeline(chainFor(128.0, "Below", nullptr));

    writeRegion(80);
    const StageId regions = f.stages().declare(import);
    StageRunner(*f.workspace, regions).run();
    ASSERT_EQ(f.objectsOf(f.background), 1);
    ASSERT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.background), 0);
    const StageId nuclei = f.stages().declare(def);
    StageRunner(*f.workspace, nuclei).run();
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0) << "a disc anchored one row below the region was admitted";

    writeRegion(81);
    StageRunner(*f.workspace, regions).run();
    StageRunner(*f.workspace, nuclei).run();
    const std::vector<Rect64> bounds = boundsOf(f, f.nuclei);
    ASSERT_EQ(bounds.size(), 1u) << "the disc anchored in the region's last row was not admitted alone";
    EXPECT_EQ(bounds[0].y, 80);
    EXPECT_EQ(bounds[0].x, 80);
}

// A cells stage seeded by nuclei, a layer above cells: the staleness graph stays acyclic
// (SDS 04 4.5), so re-running either stage and then whichever is stale settles.
TEST(StageRunner, NucleiSeededCellsPairSettles) {
    Fixture f;
    LayerLifecycle& l = f.workspace->layerLifecycle();
    const LayerId cellLayer = l.declareSemantic("cell_bodies", f.tissue);
    const LayerId seedLayer = l.declareSemantic("seeds", cellLayer);
    const StageId nuclei = f.stages().declare(blobStage("seed_nuclei", seedLayer));
    StageDefinition c("seeded_cells");
    c.readsLayer(seedLayer).writesLayer(cellLayer).pipeline(blobChain());
    const StageId cells = f.stages().declare(c);
    StageRunner(*f.workspace, nuclei).run();
    StageRunner(*f.workspace, cells).run();

    const std::vector<StageId> pair = {nuclei, cells};
    // Re-runs `first`, then the first stale stage of the pair while any is, at most four
    // times; returns how many extra runs it took.
    const auto settle = [&](StageId first) {
        StageRunner(*f.workspace, first).run();
        int extra = 0;
        for (; extra < 4; ++extra) {
            const auto stale =
                std::find_if(pair.begin(), pair.end(), [&](StageId s) { return f.stages().isStale(s); });
            if (stale == pair.end()) break;
            StageRunner(*f.workspace, *stale).run();
        }
        return extra;
    };
    for (const StageId first : pair) {
        EXPECT_LE(settle(first), 2) << "re-running " << f.stages().name(first) << " did not settle";
        for (const StageId s : pair) {
            EXPECT_FALSE(f.stages().isStale(s)) << f.stages().name(s);
            EXPECT_EQ(f.stages().status(s), StageStatus::Complete) << f.stages().name(s);
        }
    }
}

namespace {

// The blur chain of a raster-writing stage.
PipelineSpec blurChain() {
    PipelineSpec spec;
    spec.operation("pixel.gaussian_blur", OperationParameters());
    return spec;
}

// A chain of the auxiliary probe, reading the input bound as `binding`.
PipelineSpec probeChain(const char* binding) {
    PipelineSpec spec;
    spec.operation("test.ws.auxProbe", OperationParameters().setString("binding", binding));
    return spec;
}

// A raster sink that keeps a copy of every Float32 tile it is given.
class CopyingRasterSink : public RasterSink {
public:
    void writeTile(const BlockView& tile) override {
        std::lock_guard<std::mutex> lock(mutex_);
        tiles_.push_back(makeView(tile.level(), tile.slideRect(), tile.width(), tile.height(), DataType::Float32,
                                  tile.planeCount(), [&tile](int64_t x, int64_t y, int32_t plane) {
                                      const uint8_t* row = static_cast<const uint8_t*>(tile.planeData(plane)) +
                                                           y * tile.planeRowStrideBytes(plane);
                                      return static_cast<double>(reinterpret_cast<const float*>(row)[x]);
                                  }));
    }
    void flush() override {}
    int64_t tilesWritten() const override { return static_cast<int64_t>(tiles_.size()); }
    const std::vector<std::unique_ptr<OwnedView>>& tiles() const { return tiles_; }

private:
    std::mutex mutex_;
    std::vector<std::unique_ptr<OwnedView>> tiles_;
};

// The kinds of the journal's events, in order.
std::vector<EventKind> eventKinds(Fixture& f) {
    std::vector<EventKind> kinds;
    const EventCursorPtr cursor = f.workspace->store()->events().subscribe(EventJournal::kFromBeginning);
    while (cursor->next(0)) kinds.push_back(cursor->current().kind());
    return kinds;
}

// The index of the first event of `kind`; -1 when there is none.
int64_t firstOf(const std::vector<EventKind>& kinds, EventKind kind) {
    for (size_t i = 0; i < kinds.size(); ++i) {
        if (kinds[i] == kind) return static_cast<int64_t>(i);
    }
    return -1;
}

// A raster the blur stage writes: three Float32 planes, as the blur of an RGB slide.
RasterId declareProb(Fixture& f) {
    return f.workspace->store()->rasters().declare(RasterDeclaration("prob", DataType::Float32, 3));
}

} // namespace

TEST(StageRunner, WrittenRasterIsPublishedOnSuccess) {
    Fixture f;
    const RasterId prob = declareProb(f);
    StageDefinition def("blur");
    def.writesRaster(prob).pipeline(blurChain());
    const StageId id = f.stages().declare(def);
    RasterRegistry& rasters = f.workspace->store()->rasters();
    EXPECT_FALSE(rasters.isPopulated(prob));

    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    ASSERT_TRUE(rasters.isPopulated(prob));
    EXPECT_EQ(rasters.writerStage(prob), id);

    // The same blur run directly: the sink keeps a copy of each tile the pipeline writes.
    CopyingRasterSink direct;
    Pipeline reference(f.workspace->scene(), f.workspace->scratchConfiguration(), blurChain());
    reference.rasterSink(&direct);
    reference.run(nullptr, CancellationToken());
    ASSERT_FALSE(direct.tiles().empty());

    // Every stored tile of the same rect and level matches it; some sample is non-zero
    // (an empty raster reads as zeros) and some is below white (a disc edge).
    const TileRasterSourcePtr stored = rasters.sourceFor(prob);
    bool nonZero = false, edge = false;
    for (const auto& tile : direct.tiles()) {
        const BlockView& want = tile->view;
        auto got = makeView(want.level(), want.slideRect(), want.width(), want.height(), DataType::Float32, 3, 7.0);
        stored->fillTile(got->view);
        for (int32_t plane = 0; plane < 3; ++plane) {
            for (int64_t y = 0; y < want.height(); ++y) {
                const float* a = reinterpret_cast<const float*>(static_cast<const uint8_t*>(want.planeData(plane)) +
                                                                y * want.planeRowStrideBytes(plane));
                const float* b = reinterpret_cast<const float*>(static_cast<const uint8_t*>(got->view.planeData(plane)) +
                                                                y * got->view.planeRowStrideBytes(plane));
                for (int64_t x = 0; x < want.width(); ++x) {
                    ASSERT_NEAR(a[x], b[x], 1e-3) << "plane " << plane << " at (" << x << ", " << y << ")";
                    nonZero = nonZero || b[x] > 0.0f;
                    edge = edge || (b[x] > 0.0f && b[x] < 250.0f);
                }
            }
        }
    }
    EXPECT_TRUE(nonZero);
    EXPECT_TRUE(edge) << "the compared tiles cover a disc edge";
}

TEST(StageRunner, StoredRasterIsReadByBinding) {
    testing_support::registerAuxProbe();
    testing_support::resetAuxProbe();
    Fixture f;
    const RasterId prob = declareProb(f);
    StageDefinition blur("blur");
    blur.writesRaster(prob).pipeline(blurChain());
    const StageId first = f.stages().declare(blur);
    StageDefinition probe("probe");
    probe.readsRaster("prob", prob).pipeline(probeChain("prob"));
    const StageId second = f.stages().declare(probe);

    bool dependsOnFirst = false;
    for (int32_t i = 0; i < f.stages().dependencyCount(second); ++i) {
        dependsOnFirst = dependsOnFirst || f.stages().dependencyAt(second, i) == first;
    }
    EXPECT_TRUE(dependsOnFirst);

    StageRunner second1(*f.workspace, second);
    EXPECT_NE(messageOf(second1).find("blur"), std::string::npos) << "refused until the writer is complete";
    EXPECT_EQ(testing_support::auxProbeTiles("prob"), 0);

    StageRunner(*f.workspace, first).run();
    StageRunner(*f.workspace, second).run();
    EXPECT_EQ(f.stages().status(second), StageStatus::Complete);
    EXPECT_GT(testing_support::auxProbeTiles("prob"), 0);
}

TEST(StageRunner, RerunOfSelfReadingStageDoesNotSeeItsPriorOutput) {
    testing_support::registerAuxProbe();
    Fixture f;
    const RasterId prob = declareProb(f);
    PipelineSpec spec;
    spec.operation("test.ws.auxAdd", OperationParameters().setString("binding", "self"));
    StageDefinition def("accumulate");
    def.readsRaster("self", prob).writesRaster(prob).pipeline(spec);
    const StageId id = f.stages().declare(def);
    RasterRegistry& rasters = f.workspace->store()->rasters();

    // The whole 600 x 600 raster, all three planes, as stored.
    const auto samples = [&rasters, prob] {
        auto view = makeView(0, Rect64{0, 0, 600, 600}, 600, 600, DataType::Float32, 3, -1.0);
        rasters.sourceFor(prob)->fillTile(view->view);
        std::vector<float> values;
        for (const std::vector<uint8_t>& plane : view->buffers) {
            const float* begin = reinterpret_cast<const float*>(plane.data());
            values.insert(values.end(), begin, begin + plane.size() / sizeof(float));
        }
        return values;
    };
    const auto rasterFiles = [&rasters] {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(fs::u8path(rasters.directory()))) {
            if (entry.is_regular_file()) files.push_back(entry.path());
        }
        return files;
    };

    StageRunner(*f.workspace, id).run();
    ASSERT_TRUE(rasters.isPopulated(prob));
    const std::vector<float> first = samples();
    ASSERT_TRUE(std::any_of(first.begin(), first.end(), [](float v) { return v > 0.0f; }));
    const std::vector<fs::path> firstFiles = rasterFiles();
    ASSERT_FALSE(firstFiles.empty());

    StageRunner rerun(*f.workspace, id);
    rerun.run();
    EXPECT_TRUE(rerun.isRerun());
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_TRUE(samples() == first) << "the re-run read its own prior output";
    for (const fs::path& file : firstFiles) {
        EXPECT_FALSE(fs::exists(file)) << "the prior raster file was not released and deleted: " << file.u8string();
    }
}

TEST(StageRunner, RasterWrittenByAnotherStageIsRefusedBeforeAnyWrite) {
    Fixture f;
    const RasterId prob = declareProb(f);
    StageDefinition owner("blur");
    owner.writesRaster(prob).pipeline(blurChain());
    const StageId first = f.stages().declare(owner);
    // The second writer also writes a layer, so a run that got past the gate would have
    // discarded and rewritten it.
    StageDefinition rival("rival");
    rival.writesLayer(f.nuclei).writesRaster(prob).pipeline(blobChain());
    const StageId second = f.stages().declare(rival);
    f.workspace->store()->stageStateWriter().setStatus(second, StageStatus::Complete);  // as if it had run
    RasterRegistry& rasters = f.workspace->store()->rasters();
    ASSERT_FALSE(rasters.isPopulated(prob));
    StageRunner(*f.workspace, first).run();
    ASSERT_EQ(rasters.writerStage(prob), first);
    const int64_t discardsBefore = discardEventsOf(f, second);

    StageRunner runner(*f.workspace, second);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_EQ(stageName, "rival");
    EXPECT_NE(message.find("stage \"rival\""), std::string::npos) << message;
    EXPECT_NE(message.find("\"prob\""), std::string::npos) << message;
    EXPECT_NE(message.find("\"blur\""), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(second), StageStatus::Complete) << "refused at the gate";
    EXPECT_EQ(discardEventsOf(f, second), discardsBefore);
    EXPECT_EQ(rasters.writerStage(prob), first);
}

TEST(StageRunner, LayerAsRasterIsBound) {
    testing_support::registerAuxProbe();
    testing_support::resetAuxProbe();
    Fixture f;
    const StageId first = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageDefinition probe("probe");
    probe.readsLayerAsRaster("coarse", f.nuclei, LayerRasterContent::Membership).pipeline(probeChain("coarse"));
    const StageId second = f.stages().declare(probe);

    StageRunner(*f.workspace, first).run();
    StageRunner(*f.workspace, second).run();
    EXPECT_EQ(f.stages().status(second), StageStatus::Complete);
    EXPECT_GT(testing_support::auxProbeTiles("coarse"), 0);
}

TEST(StageRunner, LayerAsRasterThroughAQuerySelectsObjects) {
    testing_support::registerAuxProbe();
    testing_support::resetAuxProbe();
    Fixture f;
    const StageId first = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageRunner(*f.workspace, first).run();

    // The nine discs are equal in every measurement, so the query selects by position: the
    // left column of three discs ("left"), with a measurement bound every disc passes.
    StageDefinition probe("probe");
    probe.readsLayerAsRaster("all", f.nuclei, LayerRasterContent::Membership)
        .readsLayerAsRaster("left",
                            ObjectQuery()
                                .layer(f.nuclei)
                                .intersecting(Rect64{0, 0, 200, 600})
                                .measurementAtLeast("area", 1.0),
                            LayerRasterContent::Membership);
    PipelineSpec both = probeChain("all");
    both.operation("test.ws.auxProbe", OperationParameters().setString("binding", "left"));
    probe.pipeline(both);
    const StageId second = f.stages().declare(probe);
    StageRunner(*f.workspace, second).run();

    EXPECT_EQ(f.stages().status(second), StageStatus::Complete);
    const int64_t all = testing_support::auxProbeForeground("all");
    const int64_t left = testing_support::auxProbeForeground("left");
    EXPECT_GT(left, 0);
    EXPECT_LT(left, all);
}

TEST(StageRunner, FlushOrderObjectsEdgesAnnotationsRaster) {
    Fixture f;
    // The blobs chain ends in one Int32 label plane, which is what the stage's raster stores.
    const RasterId mask = f.workspace->store()->rasters().declare(RasterDeclaration("mask", DataType::Int32, 1));
    const PipelineSpec spec = blobChain();
    StageDefinition def("both");
    def.writesLayer(f.nuclei).writesRaster(mask).pipeline(spec);
    const StageId id = f.stages().declare(def);
    StageRunner(*f.workspace, id).run();

    const std::vector<EventKind> kinds = eventKinds(f);
    const int64_t objects = firstOf(kinds, EventKind::ObjectsAdded);
    const int64_t raster = firstOf(kinds, EventKind::RasterWritten);
    ASSERT_GE(objects, 0);
    ASSERT_GE(raster, 0);
    EXPECT_LT(objects, raster);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
}

namespace {

namespace ts = slideio::processor::testing_support;

// 256-pixel tiles over the 600 x 600 slide: three tile rows, so a fault can sit in the second.
Configuration smallTiles() {
    return ConfigurationBuilder(Configuration::defaults()).tileSize(256, 256).tileSizeFromSlide(false).build();
}

// The blob chain with a pass-through probe after the grey conversion; the probe fails at
// level pixel (10, 300), a tile of the second row, while failures are armed.
PipelineSpec probedChain(int64_t failKind) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("test.probe", OperationParameters()
                                     .setInt("failX", 10)
                                     .setInt("failY", 300)
                                     .setInt("failKind", failKind)
                                     .setInt("copy", 1));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

// Registers the probe and restores its arming however the test ends.
struct ProbeGuard {
    ProbeGuard() {
        ts::registerProbeOperation();
        ts::ProbeOperation::resetCounters();
        ts::ProbeOperation::setFailuresArmed(true);
    }
    ~ProbeGuard() { ts::ProbeOperation::setFailuresArmed(true); }
};

// Captures the library's log for the life of the object; the sink is process-global.
class CaptureLog : public LogSink {
public:
    CaptureLog() { setLogSink(std::shared_ptr<LogSink>(this, [](LogSink*) {})); }
    ~CaptureLog() override { setLogSink(nullptr); }
    void write(LogLevel level, const char* message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.emplace_back(level, message);
    }
    std::vector<std::pair<LogLevel, std::string>> entries() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::pair<LogLevel, std::string>> entries_;
};

// Cancels the source on the first progress report.
class CancelOnFirst : public ProgressObserver {
public:
    explicit CancelOnFirst(CancellationSource& source) : source_(source) {}
    void onProgress(const char*, double, int64_t, int64_t) override { source_.cancel(); }

private:
    CancellationSource& source_;
};

// Cancels the source once the run's tiles are done and its pipeline has joined its worker
// threads: each worker that reports progress cancels as it exits. The pipeline no longer
// consults the token by then, so only the runner itself can notice.
class CancelWhenWorkersExit : public ProgressObserver {
public:
    explicit CancelWhenWorkersExit(CancellationSource& source) : source_(source) {}
    void onProgress(const char*, double, int64_t, int64_t) override {
        if (std::this_thread::get_id() == caller_) return;  // a report of the calling thread, which lives on
        thread_local AtExit atExit;
        atExit.source = &source_;
    }

private:
    struct AtExit {
        CancellationSource* source = nullptr;
        ~AtExit() {
            if (source != nullptr) source->cancel();
        }
    };
    CancellationSource& source_;
    const std::thread::id caller_ = std::this_thread::get_id();
};

ObjectRecord unitSquare(LayerId layer, int64_t x, int64_t y) {
    const Point64 points[] = {{x, y}, {x + 1, y}, {x + 1, y + 1}, {x, y + 1}};
    Polygon polygon;
    polygon.addRing(points, 4, false);
    ObjectRecord record;
    record.setLayer(layer);
    record.setGeometry(polygon);
    return record;
}

// The identifiers of the objects of a layer, sorted.
std::vector<ObjectId> idsOf(Fixture& f, LayerId layer) {
    std::vector<ObjectId> ids;
    const CursorPtr cursor = f.workspace->store()->objects().query(ObjectQuery().layer(layer));
    while (cursor->next()) ids.push_back(cursor->current().id());
    std::sort(ids.begin(), ids.end(), [](ObjectId a, ObjectId b) { return a.anchorPacked() < b.anchorPacked(); });
    return ids;
}

StageId declareProbed(Fixture& f, int64_t failKind) {
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).pipeline(probedChain(failKind));
    return f.stages().declare(def);
}

} // namespace

TEST(StageRunner, TileFaultFailsStageAndLeavesPriorStateIntact) {
    ProbeGuard guard;
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId background = f.stages().declare(blobStage("background", f.background));
    StageRunner(*f.workspace, background).run();
    const int64_t backgroundObjects = f.objectsOf(f.background);
    ASSERT_EQ(backgroundObjects, 9);
    const AnnotationStore& annotations = f.workspace->store()->annotations();
    const int64_t labelsBefore = annotations.labelAnnotationCount();
    const int64_t measurementsBefore = annotations.measurementAnnotationCount();
    const StageId nuclei = declareProbed(f, 0);

    StageRunner runner(*f.workspace, nuclei);
    try {
        runner.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
        EXPECT_TRUE(e.hasTile());
        EXPECT_EQ(e.tileX(), 0);
        EXPECT_EQ(e.tileY(), 1);
        EXPECT_NE(std::string(e.cause()).find("deliberate failure"), std::string::npos);
    }
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Failed);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), 0);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), 0);
    EXPECT_EQ(annotations.labelAnnotationCount(), labelsBefore) << "the failed stage left no labels";
    EXPECT_EQ(annotations.measurementAnnotationCount(), measurementsBefore) << "nor measurements";
    EXPECT_GE(discardEventsOf(f, nuclei), 3) << "objects, edges and annotations were each discarded";
    EXPECT_EQ(f.stages().status(background), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.background), backgroundObjects);
    EXPECT_EQ(runner.objectsWritten(), 0);
    EXPECT_EQ(runner.edgesAsserted(), 0);
}

TEST(StageRunner, IoErrorBecomesStageError) {
    ProbeGuard guard;
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId nuclei = declareProbed(f, 1);
    try {
        StageRunner(*f.workspace, nuclei).run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
        EXPECT_NE(std::string(e.cause()).find("deliberate failure"), std::string::npos);
    }
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Failed);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
}

TEST(StageRunner, CancellationRecordsCancelledWithOutcome) {
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId nuclei = f.stages().declare(blobStage("nuclei", f.nuclei));
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner runner(*f.workspace, nuclei);
    runner.progress(&observer).cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
    }
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Cancelled);
    const StageStateReader& states = f.workspace->store()->stageStates();
    EXPECT_STREQ(states.outcome(nuclei), "cancelled");
    EXPECT_STREQ(states.counters(nuclei), "{}");
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(runner.objectsWritten(), 0);
}

TEST(StageRunner, FailureRecordsTheErrorTextAsOutcome) {
    ProbeGuard guard;
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId nuclei = declareProbed(f, 0);
    const StageStateReader& states = f.workspace->store()->stageStates();
    EXPECT_THROW(StageRunner(*f.workspace, nuclei).run(), StageError);
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Failed);
    EXPECT_NE(std::string(states.outcome(nuclei)).find("deliberate failure"), std::string::npos)
        << states.outcome(nuclei);
    EXPECT_STREQ(states.counters(nuclei), "{}");

    // A run that completes clears the outcome of the one before, and a failure after it
    // replaces its counters.
    ts::ProbeOperation::setFailuresArmed(false);
    StageRunner(*f.workspace, nuclei).run();
    EXPECT_STREQ(states.outcome(nuclei), "");
    EXPECT_NE(std::string(states.counters(nuclei)).find("\"objectsWritten\":9"), std::string::npos)
        << states.counters(nuclei);
    ts::ProbeOperation::setFailuresArmed(true);
    EXPECT_THROW(StageRunner(*f.workspace, nuclei).run(), StageError);
    EXPECT_STREQ(states.counters(nuclei), "{}");
}

TEST(StageRunner, CompletionStoresTheCounters) {
    Fixture f;
    const StageId nuclei = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageRunner runner(*f.workspace, nuclei);
    runner.run();
    ASSERT_EQ(runner.objectsWritten(), 9);

    const StageStateReader& states = f.workspace->store()->stageStates();
    EXPECT_STREQ(states.outcome(nuclei), "");
    rapidjson::Document counters;
    counters.Parse(states.counters(nuclei));
    ASSERT_FALSE(counters.HasParseError()) << states.counters(nuclei);
    ASSERT_TRUE(counters.IsObject());
    const std::vector<std::pair<std::string, int64_t>> expected = {
        {"objectsWritten", runner.objectsWritten()},     {"edgesAsserted", runner.edgesAsserted()},
        {"derivedEdges", runner.derivedEdges()},         {"truncatedObjects", runner.truncatedObjects()},
        {"droppedPixels", runner.droppedPixels()},       {"removedObjects", runner.removedObjects()},
        {"keptWholeObjects", runner.keptWholeObjects()}, {"oversizeObjects", runner.oversizeObjects()},
        {"mergedObjects", runner.mergedObjects()},       {"objectsImported", runner.objectsImported()},
        {"labelsRegistered", runner.labelsRegistered()}, {"featuresSkipped", runner.featuresSkipped()},
        {"objectsAnnotated", runner.objectsAnnotated()}, {"objectsSkipped", runner.objectsSkipped()}};
    std::vector<std::pair<std::string, int64_t>> stored;
    for (const auto& member : counters.GetObject()) {
        ASSERT_TRUE(member.value.IsInt64()) << member.name.GetString();
        stored.emplace_back(member.name.GetString(), member.value.GetInt64());
    }
    EXPECT_EQ(stored, expected);
    // A tile stage imports nothing.
    EXPECT_EQ(runner.objectsImported(), 0);
    EXPECT_EQ(runner.labelsRegistered(), 0);
    EXPECT_EQ(runner.featuresSkipped(), 0);
    // Nor does it run a rule.
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 0);
}

// The cancellation comes after the pipeline finished and handed its objects to the store:
// the stage is Cancelled and empty, not Complete.
TEST(StageRunner, CancellationAfterThePipelineStillRecordsCancelled) {
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId nuclei = f.stages().declare(blobStage("nuclei", f.nuclei));
    CancellationSource source;
    CancelWhenWorkersExit observer(source);
    StageRunner runner(*f.workspace, nuclei);
    runner.progress(&observer).cancellation(source.token());
    EXPECT_THROW(runner.run(), CancelledError);
    ASSERT_TRUE(source.token().isCancelled());
    EXPECT_GE(firstOf(eventKinds(f), EventKind::ObjectsAdded), 0) << "the pipeline did not finish";

    const StageStateReader& states = f.workspace->store()->stageStates();
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Cancelled);
    EXPECT_STREQ(states.outcome(nuclei), "cancelled");
    EXPECT_STREQ(states.counters(nuclei), "{}");
    EXPECT_EQ(f.workspace->store()->objects().count(
                  ObjectQuery().layer(f.nuclei).visibility(StageVisibility::IncludeInFlight)),
              0);
    EXPECT_EQ(runner.objectsWritten(), 0);
}

TEST(StageRunner, ADependentOfACancelledStageIsBlocked) {
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId background = f.stages().declare(blobStage("background", f.background));
    StageDefinition def("nuclei");
    def.readsLayer(f.background).writesLayer(f.nuclei).pipeline(blobChain());
    const StageId nuclei = f.stages().declare(def);
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner cancelled(*f.workspace, background);
    cancelled.progress(&observer).cancellation(source.token());
    EXPECT_THROW(cancelled.run(), CancelledError);
    ASSERT_EQ(f.stages().status(background), StageStatus::Cancelled);

    EXPECT_FALSE(f.stages().isRunnable(nuclei));
    const char* name = nullptr;
    EXPECT_EQ(f.stages().runBlocker(nuclei, name), RunBlocker::DependencyIncomplete);
    EXPECT_STREQ(name, "background");
    StageRunner refused(*f.workspace, nuclei);
    EXPECT_NE(messageOf(refused).find("its dependency \"background\" is not complete"), std::string::npos);
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Pending);

    // The cancelled stage itself is runnable, and running it releases the dependent.
    StageRunner again(*f.workspace, background);
    EXPECT_TRUE(again.isRerun());
    again.run();
    EXPECT_TRUE(f.stages().isRunnable(nuclei));
}

TEST(StageRunner, RerunReplacesNotDuplicates) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageRunner first(*f.workspace, id);
    first.run();
    const std::vector<ObjectId> before = idsOf(f, f.nuclei);
    const int64_t edgesBefore = f.workspace->store()->edges().parentEdgeCount();

    StageRunner second(*f.workspace, id);
    EXPECT_TRUE(second.isRerun());
    second.run();
    EXPECT_TRUE(second.isRerun());
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
    EXPECT_EQ(idsOf(f, f.nuclei), before);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), edgesBefore);
    EXPECT_EQ(second.objectsWritten(), 9);
}

TEST(StageRunner, FailedStageReruns) {
    ProbeGuard guard;
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId id = declareProbed(f, 0);
    EXPECT_THROW(StageRunner(*f.workspace, id).run(), StageError);
    ASSERT_EQ(f.stages().status(id), StageStatus::Failed);

    ts::ProbeOperation::setFailuresArmed(false);
    StageRunner again(*f.workspace, id);
    EXPECT_TRUE(again.isRerun());
    again.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
}

TEST(StageRunner, RunningLeftByDeadProcessIsRerun) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    {
        // What a killed process leaves: the stage Running and some of its objects flushed.
        const StorePtr store = f.workspace->store();
        store->stageStateWriter().setStatus(id, StageStatus::Running);
        const ObjectWriterPtr writer = store->objects().writerForStage(id);
        for (int64_t i = 0; i < 3; ++i) writer->emit(unitSquare(f.nuclei, 1000 + 2 * i, 1000));
        writer->flush();
    }
    f.workspace->close();
    f.workspace = Workspace::open(f.workspacePath.c_str(), Configuration::defaults());
    ASSERT_EQ(f.stages().status(id), StageStatus::Running);

    StageRunner runner(*f.workspace, id);
    EXPECT_TRUE(runner.isRerun());
    runner.run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.nuclei), 9);
}

TEST(StageRunner, RerunOfDependencyStalesAndThenReleasesDependent) {
    Fixture f;
    const StageId background = f.stages().declare(blobStage("background", f.background));
    StageDefinition def("nuclei");
    def.readsLayer(f.background).writesLayer(f.nuclei).pipeline(blobChain());
    const StageId nuclei = f.stages().declare(def);

    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    ASSERT_FALSE(f.stages().isStale(nuclei));

    StageRunner(*f.workspace, background).run();
    EXPECT_TRUE(f.stages().isStale(nuclei));

    f.stages().markStale(background);
    StageRunner refused(*f.workspace, nuclei);
    std::string stage;
    const std::string message = messageOf(refused, &stage);
    EXPECT_NE(message.find("background"), std::string::npos);
    EXPECT_EQ(stage, "nuclei");

    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Complete);
    EXPECT_FALSE(f.stages().isStale(nuclei));
}

// nuclei writes a layer below the one background writes and reads nothing: only the
// LayerOrdering edge reaches it, and the re-run still marks it stale.
TEST(StageRunner, RerunMarksLayerOrderingDependentsStale) {
    Fixture f;
    const StageId tissueStage = f.stages().declare(blobStage("tissueStage", f.tissue));
    const StageId nuclei = f.stages().declare(blobStage("nuclei", f.nuclei));
    ASSERT_EQ(f.stages().dependencyCount(nuclei), 0);

    StageRunner(*f.workspace, tissueStage).run();
    StageRunner(*f.workspace, nuclei).run();
    ASSERT_FALSE(f.stages().isStale(nuclei));

    StageRunner(*f.workspace, tissueStage).run();
    EXPECT_TRUE(f.stages().isStale(nuclei));
    EXPECT_FALSE(f.stages().isStale(tissueStage));
    EXPECT_EQ(f.stages().staleness().causeCount(nuclei), 1);
    EXPECT_EQ(f.stages().staleness().causeAt(nuclei, 0), tissueStage);
    EXPECT_EQ(f.stages().staleness().causeReasonAt(nuclei, 0), StalenessReason::LayerOrdering);
}

TEST(StageRunner, RerunOfCellsLeavesAttachedNucleiUntouched) {
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId outer = life.declareSemantic("outer", f.tissue);
    const LayerId inner = life.declareSemantic("inner", outer);
    const StageId nucleiStage = f.stages().declare(blobStage("nuclei", inner));
    StageDefinition def("cells");
    def.readsLayer(inner).writesLayer(outer).pipeline(blobChain());
    const StageId cellsStage = f.stages().declare(def);

    StageRunner(*f.workspace, nucleiStage).run();
    StageRunner(*f.workspace, cellsStage).run();
    ASSERT_EQ(f.objectsOf(inner), 9);
    ASSERT_EQ(f.objectsOf(outer), 9);

    // No catalog operation asserts parents, so the test does it as the cells stage: each
    // nucleus sits in the cell found at the same place.
    const std::vector<ObjectId> nuclei = idsOf(f, inner);
    const std::vector<ObjectId> cells = idsOf(f, outer);
    ASSERT_EQ(nuclei.size(), cells.size());
    {
        const EdgeWriterPtr edges = f.workspace->store()->edges().writerForStage(cellsStage);
        for (size_t i = 0; i < nuclei.size(); ++i) edges->assertParent(nuclei[i], cells[i]);
        edges->flush();
    }
    ASSERT_EQ(f.workspace->store()->edges().parentEdgeCount(), 9);

    StageRunner again(*f.workspace, cellsStage);
    again.run();
    EXPECT_TRUE(again.isRerun());
    EXPECT_EQ(f.objectsOf(inner), 9);
    EXPECT_EQ(idsOf(f, inner), nuclei);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), 0) << "the discard removed the cells stage's edges";
    EXPECT_EQ(f.objectsOf(outer), 9);
}

TEST(StageRunner, RunSlotIsReleasedAfterFailureAndCancellation) {
    ProbeGuard guard;
    Fixture f(SlideKind::Blobs, 1, smallTiles());
    const StageId failing = declareProbed(f, 0);
    StageDefinition other("other");
    other.writesLayer(f.background).pipeline(blobChain());
    const StageId later = f.stages().declare(other);

    EXPECT_THROW(StageRunner(*f.workspace, failing).run(), StageError);
    StageRunner(*f.workspace, later).run();
    EXPECT_EQ(f.stages().status(later), StageStatus::Complete);

    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner cancelled(*f.workspace, later);
    cancelled.progress(&observer).cancellation(source.token());
    EXPECT_THROW(cancelled.run(), CancelledError);
    EXPECT_EQ(f.stages().status(later), StageStatus::Cancelled);

    StageRunner(*f.workspace, later).run();
    EXPECT_EQ(f.stages().status(later), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.background), 9);
}

TEST(StageRunner, GateRefusalWrapsThePipelineError) {
    Fixture f;
    StageDefinition def("two");
    def.writesLayer(f.nuclei).writesLayer(f.cells).pipeline(blobChain());
    const StageId id = f.stages().declare(def);
    try {
        StageRunner(*f.workspace, id).run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "two");
        const std::string cause = e.cause();
        EXPECT_NE(cause.find("Pipeline::validate"), std::string::npos) << "the pipeline's own error: " << cause;
        EXPECT_STREQ(e.operationName(), "segment.connected_components") << "copied from the pipeline's error";
        // The copied name is left out of the cause, so what() names the operation once.
        const std::string what = e.what();
        const size_t first = what.find("segment.connected_components");
        ASSERT_NE(first, std::string::npos) << what;
        EXPECT_EQ(what.find("segment.connected_components", first + 1), std::string::npos) << what;
    }
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending) << "refused at the gate";
    EXPECT_EQ(discardEventsOf(f, id), 0);
}

TEST(StageRunner, RerunWithInvalidDefinitionKeepsPriorOutput) {
    Fixture f;
    const StageId background = f.stages().declare(blobStage("background", f.background));
    StageDefinition def("nuclei");
    def.readsLayer(f.background).writesLayer(f.nuclei).pipeline(blobChain());
    const StageId nuclei = f.stages().declare(def);
    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    const std::vector<ObjectId> before = idsOf(f, f.background);
    ASSERT_EQ(before.size(), 9u);
    const int64_t discardsBefore = discardEventsOf(f, background);

    // Two definitions Pipeline::validate() refuses and a declaration-only check passes:
    // two operations targeting the one written layer, and an unregistered operation.
    PipelineSpec twoProducers = blobChain();
    twoProducers.operation("segment.connected_components", OperationParameters());
    PipelineSpec unregistered = blobChain();
    unregistered.operation("test.no_such_operation", OperationParameters());
    for (const PipelineSpec& spec : {twoProducers, unregistered}) {
        StageDefinition broken("background");
        broken.writesLayer(f.background).pipeline(spec);
        f.stages().declare(broken);  // a redeclaration marks the stage and its dependents stale
        f.stages().clearStale(nuclei);

        StageRunner runner(*f.workspace, background);
        std::string stageName;
        const std::string message = messageOf(runner, &stageName);
        EXPECT_NE(message.find("stage \"background\""), std::string::npos) << message;
        EXPECT_EQ(stageName, "background");
        EXPECT_TRUE(runner.isRerun());
        EXPECT_EQ(f.stages().status(background), StageStatus::Complete) << message;
        EXPECT_EQ(idsOf(f, f.background), before) << message;
        EXPECT_FALSE(f.stages().isStale(nuclei)) << message;
        EXPECT_EQ(discardEventsOf(f, background), discardsBefore) << message;
    }
}

TEST(StageRunner, NonStringTargetLayerIsRefusedBeforeAnyWrite) {
    Fixture f;
    PipelineSpec numbered;
    numbered.operation("pixel.colour_convert",
                       OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    numbered.operation("pixel.threshold_fixed",
                       OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    numbered.operation("segment.connected_components", OperationParameters().setInt("targetLayer", 3));
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).pipeline(numbered);
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_EQ(stageName, "nuclei");
    EXPECT_NE(message.find("targetLayer"), std::string::npos) << message;
    EXPECT_NE(message.find("string"), std::string::npos) << message;
    EXPECT_NE(message.find("segment.connected_components"), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(id), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(discardEventsOf(f, id), 0);
}

namespace {

// Makes the factory below cancel this source, when set: the factory is called while the
// runner prepares the stage's Pipeline, before the run starts.
CancellationSource* gCancelOnCreate = nullptr;

// "test.ws.nestedRun": a pass-through whose factory, once armed, runs another stage the
// first time it is called while the armed stage is Running. Pipeline::runInto() validates
// again after the runner attaches its sinks, so that call is inside the run, after the
// re-run preparation and outside any tile: what it throws reaches the runner's failure
// path as it was thrown, a StageError naming the other stage.
struct NestedRunArming {
    Workspace* workspace = nullptr;
    StageId stage;
    StageRunner* inner = nullptr;
    bool fired = false;
};
NestedRunArming gNestedRun;

class PassThroughOperation : public Operation {
public:
    explicit PassThroughOperation(const OperationParameters& parameters) : parameters_(parameters) {}
    const char* name() const override { return "test.ws.nestedRun"; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::uniform(0); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}

private:
    OperationParameters parameters_;
};

OperationPtr makeNestedRun(const OperationParameters& parameters) {
    NestedRunArming& arming = gNestedRun;
    if (arming.inner != nullptr && !arming.fired &&
        arming.workspace->stages().status(arming.stage) == StageStatus::Running) {
        arming.fired = true;
        arming.inner->run();
    }
    if (gCancelOnCreate != nullptr) gCancelOnCreate->cancel();
    return std::make_shared<PassThroughOperation>(parameters);
}

void registerNestedRun() {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered("test.ws.nestedRun")) {
        catalog.registerFactory(std::make_shared<testing_support::PrototypeFactory>(
            &makeNestedRun, "Passes its input through; runs another stage when armed", "O(1)"));
    }
}

// blobChain() behind the pass-through, declared as "nuclei", run once, then marked stale.
StageId completeStaleStage(Fixture& f) {
    registerNestedRun();
    PipelineSpec spec;
    spec.operation("test.ws.nestedRun", OperationParameters());
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).pipeline(spec);
    const StageId id = f.stages().declare(def);
    StageRunner(*f.workspace, id).run();
    f.stages().markStale(id);
    return id;
}

// Runs the stage under `source`, expecting a CancelledError that leaves the stage Complete
// with its objects.
void expectCancelledBeforeTheRun(Fixture& f, StageId id, CancellationSource& source) {
    const std::vector<ObjectId> ids = idsOf(f, f.nuclei);
    const std::string counters = f.workspace->store()->stageStates().counters(id);
    ASSERT_FALSE(ids.empty());
    StageRunner runner(*f.workspace, id);
    runner.cancellation(source.token());
    try {
        runner.run();
        ADD_FAILURE() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
    }
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_TRUE(f.stages().isStale(id));
    EXPECT_EQ(idsOf(f, f.nuclei), ids);
    EXPECT_STREQ(f.workspace->store()->stageStates().counters(id), counters.c_str());
}

} // namespace

TEST(StageRunner, ACancelledTokenLeavesAStaleStageAsItWas) {
    Fixture f;
    const StageId id = completeStaleStage(f);
    CancellationSource source;
    source.cancel();
    expectCancelledBeforeTheRun(f, id, source);
}

TEST(StageRunner, ACancellationDuringThePreparationChangesNothing) {
    Fixture f;
    const StageId id = completeStaleStage(f);
    CancellationSource source;
    gCancelOnCreate = &source;
    expectCancelledBeforeTheRun(f, id, source);
    gCancelOnCreate = nullptr;
    EXPECT_TRUE(source.token().isCancelled()) << "the factory was never called";
}

TEST(StageRunner, NestedStageErrorNamesTheOuterStage) {
    registerNestedRun();
    Fixture f;
    PipelineSpec spec;
    spec.operation("test.ws.nestedRun", OperationParameters());
    StageDefinition outerDef("first");
    outerDef.pipeline(spec);
    const StageId first = f.stages().declare(outerDef);
    const StageId second = f.stages().declare(blobStage("second", f.background));
    StageRunner inner(*f.workspace, second);
    gNestedRun = NestedRunArming{f.workspace.get(), first, &inner, false};
    try {
        StageRunner(*f.workspace, first).run();
        ADD_FAILURE() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "first") << e.what();
        EXPECT_NE(std::string(e.cause()).find("\"second\" cannot run"), std::string::npos) << e.what();
    }
    const bool fired = gNestedRun.fired;
    gNestedRun = NestedRunArming();
    ASSERT_TRUE(fired) << "the factory was never called while the stage was Running";
    EXPECT_EQ(f.stages().status(first), StageStatus::Failed) << "a failure of the run, not a gate refusal";
    EXPECT_EQ(f.stages().status(second), StageStatus::Pending);
}

namespace {

// "test.ws.longFault": throws an error whose text is one ASCII byte and 3000 two-byte
// characters, so byte 4096 falls inside a character.
class LongFaultOperation : public PassThroughOperation {
public:
    using PassThroughOperation::PassThroughOperation;
    const char* name() const override { return "test.ws.longFault"; }
    void apply(OperationContext&) override { throw std::runtime_error(text()); }
    static std::string text() {
        std::string text = "x";
        for (int i = 0; i < 3000; ++i) text += "\xC3\xA9";
        return text;
    }
};

} // namespace

TEST(StageRunner, LongOutcomeIsCutAtAWholeCharacter) {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered("test.ws.longFault")) {
        catalog.registerFactory(std::make_shared<testing_support::PrototypeFactory>(
            [](const OperationParameters& p) -> OperationPtr { return std::make_shared<LongFaultOperation>(p); },
            "Throws an error with a long text", "O(1)"));
    }
    Fixture f;
    PipelineSpec spec;
    spec.operation("test.ws.longFault", OperationParameters());
    StageDefinition def("long");
    def.pipeline(spec);
    const StageId id = f.stages().declare(def);
    EXPECT_THROW(StageRunner(*f.workspace, id).run(), StageError);
    EXPECT_EQ(f.stages().status(id), StageStatus::Failed);
    const std::string outcome = f.workspace->store()->stageStates().outcome(id);
    EXPECT_EQ(outcome.size(), 4095u);
    EXPECT_TRUE(outcome == LongFaultOperation::text().substr(0, 4095));
}

TEST(StageRunner, FailureAfterObjectsReachedTheStoreDiscardsThem) {
    // One tile, one worker: the whole slide is processed before the raster write fails, so
    // all nine discs are pending however the slide's reader schedules tiles.
    const Configuration config =
        ConfigurationBuilder().tileSize(600, 600).tileSizeFromSlide(false).workerCount(1).build();
    Fixture f(SlideKind::Blobs, 1, config);
    // The blob chain ends in an Int32 plane; a Float32 raster cannot take it, so the run
    // fails while the objects are still pending in the writer, which flushes them as it is
    // destroyed. The failure path must take them out again.
    const RasterId mask = f.workspace->store()->rasters().declare(RasterDeclaration("mask", DataType::Float32, 1));
    StageDefinition def("both");
    def.writesLayer(f.nuclei).writesRaster(mask).pipeline(blobChain());
    const StageId id = f.stages().declare(def);
    EXPECT_THROW(StageRunner(*f.workspace, id).run(), StageError);
    EXPECT_EQ(f.stages().status(id), StageStatus::Failed);
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_FALSE(f.workspace->store()->rasters().isPopulated(mask));

    const std::vector<EventKind> kinds = eventKinds(f);
    ASSERT_GE(firstOf(kinds, EventKind::ObjectsAdded), 0) << "the objects reached the store";
    EXPECT_LT(firstOf(kinds, EventKind::ObjectsAdded), firstOf(kinds, EventKind::StageDiscarded));
    int64_t removed = 0;
    const EventCursorPtr cursor = f.workspace->store()->events().subscribe(EventJournal::kFromBeginning);
    while (cursor->next(0)) {
        if (cursor->current().kind() == EventKind::StageDiscarded && cursor->current().stage() == id) {
            removed = std::max(removed, cursor->current().objectCount());
        }
    }
    EXPECT_EQ(removed, 9) << "the discard removed the nine stored objects";
}

TEST(StageRunner, FailedRecordingIsLoggedAndTheOriginalPropagates) {
    ProbeGuard guard;
    // One worker, one deliberate fault; the seam makes every step of the failure recording
    // throw, so nothing depends on scheduling and the scene is never released mid-run.
    const Configuration config = ConfigurationBuilder(smallTiles()).workerCount(1).build();
    Fixture f(SlideKind::Blobs, 1, config);
    const StageId id = declareProbed(f, 0);
    CaptureLog log;
    detail::failNextStageFailureRecordingForTesting();
    try {
        StageRunner(*f.workspace, id).run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
        EXPECT_NE(std::string(e.cause()).find("deliberate failure"), std::string::npos)
            << "the run's own failure, not one of the recording's: " << e.what();
    }
    // Each line names the stage and the workspace directory (paths in diagnostics).
    const std::string where = std::string(" (") + f.workspace->path() + ")";
    int64_t named = 0;
    for (const auto& entry : log.entries()) {
        if (entry.first == LogLevel::Error && entry.second.find("StageRunner") != std::string::npos &&
            entry.second.find("\"nuclei\"") != std::string::npos) {
            EXPECT_NE(entry.second.find(where), std::string::npos) << entry.second;
            ++named;
        }
    }
    EXPECT_GE(named, 1);
    EXPECT_EQ(f.stages().status(id), StageStatus::Running) << "the recording of Failed was the step that failed";
}

TEST(StageRunner, RerunIsRunningBeforeItsOutputIsDiscarded) {
    Fixture f;
    const StageId background = f.stages().declare(blobStage("background", f.background));
    StageDefinition def("nuclei");
    def.readsLayer(f.background).writesLayer(f.nuclei).pipeline(blobChain());
    const StageId nuclei = f.stages().declare(def);
    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    ASSERT_FALSE(f.stages().isStale(nuclei));
    ASSERT_EQ(f.objectsOf(f.background), 9);

    // The first discard fails and so does the failure recording: what is left is what a
    // crash at that point leaves. The dependent is already stale and the stage Running,
    // with its prior output still there; it is not Complete.
    detail::failNextRerunDiscardForTesting();
    detail::failNextStageFailureRecordingForTesting();
    {
        CaptureLog log;
        EXPECT_THROW(StageRunner(*f.workspace, background).run(), StageError);
    }
    EXPECT_EQ(f.stages().status(background), StageStatus::Running);
    EXPECT_TRUE(f.stages().isStale(nuclei));
    // Hidden from the default view while the stage is not Complete, but still stored.
    const ObjectQuery inFlight = ObjectQuery().layer(f.background).visibility(StageVisibility::IncludeInFlight);
    EXPECT_EQ(f.objectsOf(f.background), 0) << "a Running stage's objects are not visible to later stages";
    EXPECT_EQ(f.workspace->store()->objects().count(inFlight), 9) << "the discard that failed was the first";

    // With the recording working, the same failure leaves the stage Failed and empty.
    f.workspace->store()->stageStateWriter().setStatus(background, StageStatus::Complete);
    f.stages().clearStale(nuclei);
    detail::failNextRerunDiscardForTesting();
    StageRunner failing(*f.workspace, background);
    try {
        failing.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "background");
        EXPECT_NE(std::string(e.cause()).find("injected re-run discard fault"), std::string::npos) << e.what();
    }
    EXPECT_TRUE(failing.isRerun());
    EXPECT_EQ(f.stages().status(background), StageStatus::Failed);
    EXPECT_TRUE(f.stages().isStale(nuclei));
    EXPECT_EQ(f.workspace->store()->objects().count(inFlight), 0) << "the failure recording discarded them";

    StageRunner(*f.workspace, background).run();
    StageRunner(*f.workspace, nuclei).run();
    EXPECT_EQ(f.stages().status(nuclei), StageStatus::Complete);
    EXPECT_FALSE(f.stages().isStale(nuclei));
}

TEST(StageRunner, RerunClearsThePreviousCountersWhileRunning) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    const StageStateReader& states = f.workspace->store()->stageStates();
    StageRunner(*f.workspace, id).run();
    ASSERT_NE(std::string(states.counters(id)).find("\"objectsWritten\":9"), std::string::npos);

    // The re-run's first discard and its failure recording both fail, which leaves what a
    // process that died at that point leaves: the stage Running.
    detail::failNextRerunDiscardForTesting();
    detail::failNextStageFailureRecordingForTesting();
    {
        CaptureLog log;
        EXPECT_THROW(StageRunner(*f.workspace, id).run(), StageError);
    }
    ASSERT_EQ(f.stages().status(id), StageStatus::Running);
    EXPECT_STREQ(states.counters(id), "") << "the first run's counters beside a Running status";

    StageRunner(*f.workspace, id).run();
    EXPECT_NE(std::string(states.counters(id)).find("\"objectsWritten\":9"), std::string::npos);
}

// The counters and the Complete status are one transaction: when the store refuses the
// status, the counters go with it.
TEST(StageRunner, CountersAndCompleteAreStoredTogether) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    f.workspace->close();
    f.workspace.reset();
    const std::string refuse = "CREATE TRIGGER refuse_complete BEFORE UPDATE OF status ON stages WHEN NEW.status = " +
                               std::to_string(static_cast<int>(StageStatus::Complete)) +
                               " BEGIN SELECT RAISE(ABORT, 'injected Complete fault'); END";
    rawExec(fs::u8path(f.workspacePath) / "workspace.store", refuse.c_str());
    f.workspace = Workspace::open(f.workspacePath.c_str(), Configuration::defaults());

    // The failure recording fails too, which leaves what a process that died between the
    // two writes would leave.
    detail::failNextStageFailureRecordingForTesting();
    {
        CaptureLog log;
        try {
            StageRunner(*f.workspace, id).run();
            FAIL() << "no StageError";
        } catch (const StageError& e) {
            EXPECT_NE(std::string(e.cause()).find("injected Complete fault"), std::string::npos) << e.what();
        }
    }
    ASSERT_EQ(f.stages().status(id), StageStatus::Running);
    EXPECT_STREQ(f.workspace->store()->stageStates().counters(id), "") << "counters beside a Running status";
}

// Every change of status or counters is an event with the stage's present status. Setting
// Running comes before clearing the counters, so a re-run never reports Complete again
// before it reports Running.
TEST(StageRunner, StateEventsOfARunAreRunningUntilComplete) {
    Fixture f;
    const StageId id = f.stages().declare(blobStage("nuclei", f.nuclei));
    StageRunner(*f.workspace, id).run();
    StageRunner(*f.workspace, id).run();

    std::vector<StageStatus> statuses;
    const EventCursorPtr cursor = f.workspace->store()->events().subscribe(EventJournal::kFromBeginning);
    while (cursor->next(0)) {
        const Event& event = cursor->current();
        if (event.kind() == EventKind::StageStateChanged && event.stage() == id) statuses.push_back(event.stageStatus());
    }
    // Each run: Running, counters cleared, counters stored, Complete.
    const std::vector<StageStatus> expected = {
        StageStatus::Running, StageStatus::Running, StageStatus::Running, StageStatus::Complete,
        StageStatus::Running, StageStatus::Running, StageStatus::Running, StageStatus::Complete};
    EXPECT_EQ(statuses, expected);
}

TEST(StageRunner, CancelledRunLeavesTheAnalysisLevelUnrecorded) {
    // Three levels; the stage analyses at level 2.
    Fixture f(SlideKind::Blobs, 3);
    PipelineSpec spec = blobChain();
    spec.analysisLevel(2);
    StageDefinition def("nuclei");
    def.writesLayer(f.nuclei).pipeline(spec);
    const StageId id = f.stages().declare(def);

    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner failing(*f.workspace, id);
    failing.progress(&observer).cancellation(source.token());
    EXPECT_THROW(failing.run(), CancelledError);
    EXPECT_EQ(f.stages().status(id), StageStatus::Cancelled);
    EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.nuclei), 0);

    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.stages().status(id), StageStatus::Complete);
    EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.nuclei), 2);
}

TEST(StageRunner, ReportsTruncatedObjects) {
    testing_support::registerProbeOperation();
    // A 600 x 600 slide in 200 x 300 tiles: 3 columns by 2 rows.
    Fixture f(SlideKind::Blobs, 1,
              ConfigurationBuilder().tileSize(200, 300).tileSizeFromSlide(false).workerCount(2).build());
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("test.probe", OperationParameters().setInt("truncated", 1));
    StageDefinition def("probe");
    def.pipeline(spec);
    const StageId id = f.stages().declare(def);
    StageRunner runner(*f.workspace, id);
    EXPECT_EQ(runner.truncatedObjects(), 0);
    runner.run();
    EXPECT_EQ(runner.truncatedObjects(), 6);
    runner.run();
    EXPECT_TRUE(runner.isRerun());
    EXPECT_EQ(runner.truncatedObjects(), 6) << "the second run reports its own count, not a sum";
}

// The strip slide's one marker reaches 18 of its 300 pixels at a spacing of 8; Drop reports the
// other 282, a Fail stage that passes reports none.
TEST(StageRunner, ReportsDroppedPixels) {
    Fixture f(SlideKind::Strip);
    const auto stage = [&](const char* name, LayerId layer, WatershedUnreached behaviour, int32_t spacing) {
        PipelineSpec spec;
        spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
        spec.then(makeWatershed(WatershedParameters()
                                    .minimumMarkerDistancePx(2)
                                    .maximumMarkerSpacingPx(spacing)
                                    .unreachedForeground(behaviour)));
        StageDefinition def(name);
        def.writesLayer(layer).pipeline(spec);
        return f.stages().declare(def);
    };
    const StageId drop = stage("drop", f.cells, WatershedUnreached::Drop, 8);
    StageRunner runner(*f.workspace, drop);
    EXPECT_EQ(runner.droppedPixels(), 0);
    runner.run();
    EXPECT_EQ(runner.droppedPixels(), 282);
    runner.run();
    EXPECT_TRUE(runner.isRerun());
    EXPECT_EQ(runner.droppedPixels(), 282) << "the second run reports its own count, not a sum";

    StageRunner failing(*f.workspace, stage("fail", f.nuclei, WatershedUnreached::Fail, 200));
    failing.run();
    EXPECT_EQ(failing.droppedPixels(), 0);
}

// --- provenance: the layer kinds a tagged stage needs, and the edges it stores ---------

// The grey, threshold and tagging chain: test.tagging tags its first `tagged` runs of a tile
// from `provenance` up, and names the binding "raw".
PipelineSpec taggingChain(int64_t provenance, int64_t tagged) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("test.tagging", OperationParameters().setInt("provenance", provenance).setInt("tagged", tagged));
    return spec;
}

// A stage that reads `rawLayer` as the anchors of its tags and writes `target`.
StageDefinition taggingStage(const char* name, LayerId rawLayer, LayerId target, int64_t provenance = 0,
                             int64_t tagged = 1) {
    StageDefinition def(name);
    def.readsLayerAsRaster("raw", rawLayer, LayerRasterContent::ObjectAnchor)
        .writesLayer(target)
        .pipeline(taggingChain(provenance, tagged));
    return def;
}

// The refusal a tagging stage meets at the gate: a StageError for `stage`, naming the
// operation, the binding and both layers, with nothing written.
void expectLayerKindRefusal(Fixture& f, StageId stage, const char* rawName, const char* targetName) {
    testing_support::registerAuxProbe();
    StageRunner runner(*f.workspace, stage);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_EQ(stageName, "tag");
    EXPECT_NE(message.find("stage \"tag\""), std::string::npos) << message;
    EXPECT_NE(message.find("test.tagging"), std::string::npos) << message;
    EXPECT_NE(message.find("\"raw\""), std::string::npos) << message;
    EXPECT_NE(message.find(std::string("\"") + rawName + "\""), std::string::npos) << message;
    EXPECT_NE(message.find(std::string("\"") + targetName + "\""), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(stage), StageStatus::Pending) << "refused at the gate, never Running";
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), 0);
}

TEST(StageRunner, TaggedStageWithSemanticProvenanceLayerIsRefusedBeforeAnyWrite) {
    testing_support::registerAuxProbe();
    Fixture f;
    const StageId tag = f.stages().declare(taggingStage("tag", f.tissue, f.nuclei));
    expectLayerKindRefusal(f, tag, "tissue", "nuclei");
}

TEST(StageRunner, TaggedStageWhoseBindingIsNoLayerRasterIsRefusedBeforeAnyWrite) {
    testing_support::registerAuxProbe();
    Fixture f;
    // test.tagging names the binding "raw", which the stage does not bind.
    StageDefinition def("tag");
    def.writesLayer(f.nuclei).pipeline(taggingChain(0, 1));
    const StageId tag = f.stages().declare(def);
    StageRunner runner(*f.workspace, tag);
    std::string stageName;
    const std::string message = messageOf(runner, &stageName);
    EXPECT_EQ(stageName, "tag");
    EXPECT_NE(message.find("stage \"tag\""), std::string::npos) << message;
    EXPECT_NE(message.find("binding \"raw\", which is not a layer raster"), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(tag), StageStatus::Pending) << "refused at the gate, never Running";
    EXPECT_EQ(f.objectsOf(f.nuclei), 0);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), 0);
}

TEST(StageRunner, TaggedStageWritingAPrimitiveLayerIsRefused) {
    testing_support::registerAuxProbe();
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId raw = life.declarePrimitive("raw");
    const LayerId other = life.declarePrimitive("other");
    const StageId tag = f.stages().declare(taggingStage("tag", raw, other));
    expectLayerKindRefusal(f, tag, "raw", "other");
}

// The gate judges the tagging operation's own target layer: another producer in the
// same stage may write a primitive layer, which stores no derived-from edges.
TEST(StageRunner, TaggedStageMayWriteAPrimitiveLayerThroughAnotherProducer) {
    testing_support::registerAuxProbe();
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId raw = life.declarePrimitive("raw");
    StageRunner(*f.workspace, f.stages().declare(blobStage("rawStage", raw))).run();
    const std::vector<ObjectId> rawIds = idsOf(f, raw);
    ASSERT_EQ(rawIds.size(), 9u);
    const LayerId other = life.declarePrimitive("other");

    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("test.tagging", OperationParameters()
                                       .setInt("provenance", rawIds.front().anchorPacked())
                                       .setInt("tagged", 1)
                                       .setString("targetLayer", "nuclei"));
    spec.operation("segment.connected_components", OperationParameters().setString("targetLayer", "other"));
    StageDefinition def("tag");
    def.readsLayerAsRaster("raw", raw, LayerRasterContent::ObjectAnchor)
        .writesLayer(f.nuclei)
        .writesLayer(other)
        .pipeline(spec);
    const StageId tag = f.stages().declare(def);
    StageRunner runner(*f.workspace, tag);
    runner.run();
    EXPECT_EQ(f.stages().status(tag), StageStatus::Complete);
    EXPECT_GT(runner.derivedEdges(), 0);
    EXPECT_EQ(runner.derivedEdges(), f.workspace->store()->edges().derivedFromEdgeCount());
    EXPECT_EQ(f.objectsOf(other), 9);
}

// A stage whose test.tagging asserts `edge`, tagging with the anchor of the first object
// of `taggedLayer` (already written) and writing `target`.
StageDefinition edgeTaggingStage(const char* edge, LayerId taggedLayer, LayerId target, int64_t provenance) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("test.tagging", OperationParameters()
                                       .setInt("provenance", provenance)
                                       .setInt("tagged", 1)
                                       .setString("edge", edge));
    StageDefinition def("tag");
    def.readsLayerAsRaster("raw", taggedLayer, LayerRasterContent::ObjectAnchor)
        .writesLayer(target)
        .pipeline(spec);
    return def;
}

TEST(StageRunner, ContainsTagStoresAParentEdge) {
    testing_support::registerAuxProbe();
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId cells = life.declareSemantic("outer", f.workspace->layers().pixelLayer());
    const LayerId nuclei = life.declareSemantic("inner", cells);
    StageRunner(*f.workspace, f.stages().declare(blobStage("blobs", nuclei))).run();
    const std::vector<ObjectId> rawIds = idsOf(f, nuclei);
    ASSERT_EQ(rawIds.size(), 9u);

    const StageId tag =
        f.stages().declare(edgeTaggingStage("Contains", nuclei, cells, rawIds.front().anchorPacked()));
    StageRunner runner(*f.workspace, tag);
    runner.run();
    EXPECT_EQ(f.stages().status(tag), StageStatus::Complete);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), 1);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), 0);
    ObjectId parent;
    ASSERT_TRUE(f.workspace->store()->edges().parentOf(rawIds.front(), parent));
    EXPECT_EQ(parent.layer(), cells);
}

TEST(StageRunner, ParentEdgeNeedsTheTaggedLayerBeneathTheTarget) {
    testing_support::registerAuxProbe();
    Fixture f; // nuclei and cells are siblings under tissue
    StageRunner(*f.workspace, f.stages().declare(blobStage("blobs", f.nuclei))).run();
    const std::vector<ObjectId> rawIds = idsOf(f, f.nuclei);
    ASSERT_EQ(rawIds.size(), 9u);

    const StageId tag =
        f.stages().declare(edgeTaggingStage("Contains", f.nuclei, f.cells, rawIds.front().anchorPacked()));
    StageRunner runner(*f.workspace, tag);
    const std::string message = messageOf(runner);
    EXPECT_NE(message.find("is not a proper ancestor of layer \"nuclei\""), std::string::npos) << message;
    EXPECT_NE(message.find("stage \"tag\""), std::string::npos) << message;
    EXPECT_EQ(f.stages().status(tag), StageStatus::Pending);
    EXPECT_EQ(f.objectsOf(f.cells), 0);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), 0);
}

TEST(StageRunner, NoEdgeTagStoresNoEdge) {
    testing_support::registerAuxProbe();
    Fixture f;
    StageRunner(*f.workspace, f.stages().declare(blobStage("blobs", f.nuclei))).run();
    const std::vector<ObjectId> rawIds = idsOf(f, f.nuclei);
    ASSERT_EQ(rawIds.size(), 9u);

    const StageId tag =
        f.stages().declare(edgeTaggingStage("NoEdge", f.nuclei, f.cells, rawIds.front().anchorPacked()));
    StageRunner runner(*f.workspace, tag);
    runner.run();
    EXPECT_EQ(f.stages().status(tag), StageStatus::Complete);
    EXPECT_EQ(f.workspace->store()->edges().parentEdgeCount(), 0);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), 0);
    EXPECT_GT(f.objectsOf(f.cells), 0);
}

TEST(StageRunner, TaggedStageOnADroppedPrimitiveLayerIsRefused) {
    testing_support::registerAuxProbe();
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId raw = life.declarePrimitive("raw");
    const StageId tag = f.stages().declare(taggingStage("tag", raw, f.nuclei));
    life.drop(raw);
    expectLayerKindRefusal(f, tag, "raw", "nuclei");
}

TEST(StageRunner, TaggedRunStoresDerivedFromEdges) {
    testing_support::registerAuxProbe();
    Fixture f;
    const LayerId raw = f.workspace->layerLifecycle().declarePrimitive("raw");
    const StageId rawStage = f.stages().declare(blobStage("rawStage", raw));
    StageRunner(*f.workspace, rawStage).run();
    const std::vector<ObjectId> rawIds = idsOf(f, raw);
    ASSERT_EQ(rawIds.size(), 9u);

    // The first run of each tile that holds foreground is tagged with the first raw object.
    const StageId tag =
        f.stages().declare(taggingStage("tag", raw, f.nuclei, rawIds.front().anchorPacked(), 1));
    StageRunner runner(*f.workspace, tag);
    runner.run();
    EXPECT_EQ(f.stages().status(tag), StageStatus::Complete);
    ASSERT_GT(runner.derivedEdges(), 0);
    EXPECT_EQ(runner.derivedEdges(), f.workspace->store()->edges().derivedFromEdgeCount());
    EXPECT_EQ(runner.edgesAsserted(), runner.derivedEdges());
    const CursorPtr origins = f.workspace->store()->edges().derivedFrom(rawIds.front());
    int64_t fromFirst = 0;
    while (origins->next()) ++fromFirst;
    EXPECT_EQ(fromFirst, runner.derivedEdges());
}

TEST(StageRunner, TaggedRunEdgesBeyondOneBatchCommit) {
    testing_support::registerAuxProbe();
    Fixture f;
    const LayerId raw = f.workspace->layerLifecycle().declarePrimitive("raw");
    const StageId rawStage = f.stages().declare(blobStage("rawStage", raw));
    const StageId tag = f.stages().declare(taggingStage("tag", raw, f.nuclei));

    // Seven raw objects in one row, anchored at consecutive x: the tags provenance + i of a
    // tile's first seven runs name them.
    {
        const ObjectWriterPtr rawWriter = f.workspace->store()->objects().writerForStage(rawStage);
        for (int64_t x = 0; x < 7; ++x) {
            const Point64 ring[] = {{x, 0}, {x + 1, 0}, {x + 1, 1}, {x, 1}};
            Polygon polygon;
            polygon.addRing(ring, 4, false);
            ObjectRecord record;
            record.setGeometry(polygon);
            record.setLayer(raw);
            rawWriter->emit(record);
        }
        rawWriter->flush();
    }
    f.workspace->store()->stageStateWriter().setStatus(rawStage, StageStatus::Complete);  // visible to queries
    const std::vector<ObjectId> rawIds = idsOf(f, raw);
    ASSERT_EQ(rawIds.size(), 7u);
    for (size_t i = 1; i < rawIds.size(); ++i) {
        ASSERT_EQ(rawIds[i].anchorPacked(), rawIds[0].anchorPacked() + static_cast<int64_t>(i));
    }

    const StageDefinition def = taggingStage("tag", raw, f.nuclei, rawIds.front().anchorPacked(), 7);
    Pipeline pipeline(f.workspace->scene(), f.workspace->scratchConfiguration(), def.pipeline());
    const TileRasterSourcePtr source =
        makeLayerRasterSource(f.workspace->store()->objects(), raw, LayerRasterContent::ObjectAnchor);
    pipeline.bindLayer("nuclei", f.nuclei).auxiliaryRaster("raw", source.get(), raw);
    const ObjectWriterPtr sink = f.workspace->store()->objects().writerForStage(tag);
    const EdgeWriterPtr edges = f.workspace->store()->edges().writerForStage(tag);
    edges->setBatchSizeEdges(2);
    pipeline.edgeSink(edges.get());
    pipeline.runInto(*sink, nullptr, CancellationToken());
    sink->flush();
    edges->flush();


    // Each tile of the run tags up to seven objects, so the run asserts many more edges than
    // one batch of two holds; every one of them survives the commits in between.
    const int64_t tagged = pipeline.provenanceEdgeCount();
    ASSERT_GT(tagged, 4) << "at least two batch commits";
    EXPECT_EQ(edges->assertedCount(), tagged);
    EXPECT_EQ(f.workspace->store()->edges().derivedFromEdgeCount(), tagged);
    f.workspace->store()->stageStateWriter().setStatus(tag, StageStatus::Complete);  // visible to queries
    int64_t withOrigin = 0;
    const CursorPtr stored = f.workspace->store()->objects().query(ObjectQuery().layer(f.nuclei));
    while (stored->next()) {
        const CursorPtr origins = f.workspace->store()->edges().originsOf(stored->current().id());
        if (origins->next()) ++withOrigin;
    }
    EXPECT_EQ(withOrigin, tagged) << "one edge per tagged object";
}
