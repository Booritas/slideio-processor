// Requirements: UR-RES-20, UR-RES-19, UR-STG-6, UR-STG-13, UR-EXE-4, UR-EXE-10
// An import stage run by StageRunner: a GeoJSON file's features become the objects of the
// stage's layer, under the transitions, counters and failure handling of a tile stage.
#include "common/temp_path.hpp"
#include "workspace/support/aux_probe.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/event_journal.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

// The square [x, x + 10) x [y, y + 10) as a Feature with `properties` as the members of its
// "properties" object.
std::string squareFeature(int64_t x, int64_t y, const std::string& properties = "") {
    const std::string x0 = std::to_string(x), x1 = std::to_string(x + 10);
    const std::string y0 = std::to_string(y), y1 = std::to_string(y + 10);
    return R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[)" + x0 + "," + y0 + "],[" + x1 + "," +
           y0 + "],[" + x1 + "," + y1 + "],[" + x0 + "," + y1 + "],[" + x0 + "," + y0 + R"(]]]},"properties":{)" +
           properties + "}}";
}

// A feature the importer skips: its geometry is not a polygon.
std::string pointFeature() {
    return R"({"type":"Feature","geometry":{"type":"Point","coordinates":[5,5]},"properties":{}})";
}

// A QuPath-shaped classification property.
std::string qupathClass(const std::string& name) {
    return R"("objectType":"annotation","classification":{"name":")" + name + R"(","color":[200,0,0]})";
}

std::string collection(const std::vector<std::string>& features) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < features.size(); ++i) out += (i == 0 ? "" : ",\n") + features[i];
    return out + "]}";
}

// A 600 x 600 slide in a workspace with one layer to import into, and the GeoJSON file.
struct Fixture {
    explicit Fixture(const Configuration& config = Configuration::defaults()) {
        fs::create_directories(dir.path());
        const fs::path slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1);
        workspace =
            Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
        cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
        geojson = (dir.path() / "cells.geojson").u8string();
    }
    ~Fixture() { workspace->close(); }

    void write(const std::vector<std::string>& features) { writeFile(fs::u8path(geojson), collection(features)); }

    StageId declareImport(ImportPolicy policy = ImportPolicy::Strict) {
        StageDefinition def("import");
        def.writesLayer(cells).importsFile(ImportKind::GeoJson, geojson.c_str()).importPolicy(policy);
        return workspace->stages().declare(def);
    }

    StageStatus status(StageId stage) { return workspace->stages().status(stage); }
    const StageStateReader& states() { return workspace->store()->stageStates(); }
    VocabularyRegistry& vocabulary() { return workspace->store()->vocabulary(); }

    // Every object of the layer, those of a stage that is not Complete included.
    int64_t storedObjects() {
        return workspace->store()->objects().count(
            ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    }

    // The left edges of the layer's visible objects, ascending.
    std::vector<int64_t> lefts() {
        std::vector<int64_t> out;
        const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) out.push_back(cursor->current().boundingBox().x);
        std::sort(out.begin(), out.end());
        return out;
    }

    bool journalHolds(EventKind kind) {
        const EventCursorPtr cursor = workspace->store()->events().subscribe(EventJournal::kFromBeginning);
        while (cursor->next(0)) {
            if (cursor->current().kind() == kind) return true;
        }
        return false;
    }

    TempDirectory dir;
    std::string geojson;
    WorkspacePtr workspace;
    LayerId cells;
};

// Runs the runner, expecting a StageError of the stage "import" whose text names the stage,
// the file and `text`.
void expectStageError(Fixture& f, StageRunner& runner, const std::string& text) {
    try {
        runner.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        const std::string what = e.what();
        EXPECT_STREQ(e.stageName(), "import");
        EXPECT_NE(what.find("stage \"import\""), std::string::npos) << what;
        EXPECT_NE(what.find(f.geojson), std::string::npos) << what;
        EXPECT_NE(what.find(text), std::string::npos) << what;
    }
}

// Cancels the source on the first progress report and keeps the stage it named.
class CancelOnFirst : public ProgressObserver {
public:
    explicit CancelOnFirst(CancellationSource& source) : source_(source) {}
    void onProgress(const char* stageName, double, int64_t, int64_t) override {
        stage = stageName;
        source_.cancel();
    }
    std::string stage;

private:
    CancellationSource& source_;
};

} // namespace

TEST(ImportStage, GeoJsonLandsInTheLayerAsAStage) {
    Fixture f;
    f.write({squareFeature(10, 10, qupathClass("Tumor")), pointFeature(), squareFeature(100, 10),
             squareFeature(200, 10, R"("measurements":{"Area":12.5})")});
    const StageId id = f.declareImport();
    StageRunner runner(*f.workspace, id);
    EXPECT_EQ(runner.objectsImported(), 0);
    runner.run();

    EXPECT_FALSE(runner.isRerun());
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_FALSE(f.workspace->stages().isStale(id));
    EXPECT_EQ(f.lefts(), (std::vector<int64_t>{10, 100, 200}));
    EXPECT_EQ(runner.objectsImported(), 3);
    EXPECT_EQ(runner.objectsWritten(), 3);
    EXPECT_EQ(runner.labelsRegistered(), 0);
    EXPECT_EQ(runner.featuresSkipped(), 1);
    EXPECT_STREQ(f.states().outcome(id), "");
    EXPECT_STREQ(f.states().counters(id),
                 R"({"objectsWritten":3,"edgesAsserted":0,"derivedEdges":0,"truncatedObjects":0,"droppedPixels":0,)"
                 R"("removedObjects":0,"keptWholeObjects":0,"oversizeObjects":0,"objectsImported":3,)"
                 R"("labelsRegistered":0,"featuresSkipped":1})");
}

TEST(ImportStage, RerunReplacesTheObjects) {
    Fixture f;
    f.write({squareFeature(10, 10), squareFeature(100, 10)});
    const StageId id = f.declareImport();
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.lefts(), (std::vector<int64_t>{10, 100}));

    // One square stays where it was, so an object left behind would collide with it.
    f.write({squareFeature(100, 10), squareFeature(200, 10), squareFeature(300, 10)});
    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_TRUE(again.isRerun());
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.lefts(), (std::vector<int64_t>{100, 200, 300}));
    EXPECT_EQ(again.objectsImported(), 3);
    EXPECT_EQ(f.storedObjects(), 3);
}

TEST(ImportStage, StrictUnknownLabelFailsTheStageNamingIt) {
    Fixture f;
    f.vocabulary().setImportPolicy(ImportPolicy::Permissive);  // the stage's Strict decides, not this
    f.write({squareFeature(10, 10, qupathClass("Tumor")), squareFeature(100, 10, qupathClass("my-weird-class"))});
    const StageId id = f.declareImport();
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "my-weird-class");

    EXPECT_EQ(f.status(id), StageStatus::Failed);
    const std::string outcome = f.states().outcome(id);
    EXPECT_NE(outcome.find("my-weird-class"), std::string::npos) << outcome;
    EXPECT_NE(outcome.find(f.geojson), std::string::npos) << outcome;
    EXPECT_STREQ(f.states().counters(id), "{}");
    EXPECT_EQ(f.storedObjects(), 0);
    EXPECT_EQ(runner.objectsImported(), 0);
    LabelId label;
    EXPECT_FALSE(f.vocabulary().find("my-weird-class", label));
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Permissive) << "the policy was not restored";
}

// ImportPolicy::Permissive as the importer defines it (UR-RES-19): the label is registered
// and its object imported; only a feature without usable geometry is skipped.
TEST(ImportStage, PermissiveRegistersTheUnknownLabelAndRestoresThePolicy) {
    Fixture f;
    ASSERT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Strict);
    f.write({squareFeature(10, 10, qupathClass("my-weird-class")), pointFeature()});
    const StageId id = f.declareImport(ImportPolicy::Permissive);
    StageRunner runner(*f.workspace, id);
    runner.run();

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsImported(), 1);
    EXPECT_EQ(runner.labelsRegistered(), 1);
    EXPECT_EQ(runner.featuresSkipped(), 1);
    LabelId label;
    EXPECT_TRUE(f.vocabulary().find("my-weird-class", label));
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Strict) << "the policy was not restored";
}

TEST(ImportStage, CancelLeavesNothingAndCancelled) {
    // Two objects a batch: the first progress report follows a committed batch.
    Fixture f(ConfigurationBuilder(Configuration::defaults()).objectBatchSize(2).build());
    std::vector<std::string> features;
    for (int64_t i = 0; i < 9; ++i) features.push_back(squareFeature(10 + 50 * i, 10));
    f.write(features);
    const StageId id = f.declareImport(ImportPolicy::Permissive);
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        const std::string what = e.what();
        EXPECT_STREQ(e.stageName(), "import");
        EXPECT_NE(what.find("stage \"import\" was cancelled"), std::string::npos) << what;
        EXPECT_NE(what.find(f.geojson), std::string::npos) << what;
    }

    EXPECT_EQ(observer.stage, "import");
    EXPECT_TRUE(f.journalHolds(EventKind::ObjectsAdded)) << "no batch was committed before the cancellation";
    EXPECT_EQ(f.storedObjects(), 0);
    EXPECT_EQ(f.status(id), StageStatus::Cancelled);
    EXPECT_STREQ(f.states().outcome(id), "cancelled");
    EXPECT_STREQ(f.states().counters(id), "{}");
    EXPECT_EQ(runner.objectsImported(), 0);
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Strict) << "the policy was not restored";
}

// The second pass fails once batches are committed: two features with one anchor collide.
TEST(ImportStage, FailureAfterACommittedBatchLeavesNothing) {
    Fixture f(ConfigurationBuilder(Configuration::defaults()).objectBatchSize(2).build());
    f.write({squareFeature(10, 10), squareFeature(100, 10), squareFeature(200, 10), squareFeature(10, 10)});
    const StageId id = f.declareImport();
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "cause");
    EXPECT_TRUE(f.journalHolds(EventKind::ObjectsAdded)) << "no batch was committed before the failure";
    EXPECT_EQ(f.storedObjects(), 0);
    EXPECT_EQ(f.status(id), StageStatus::Failed);
}

TEST(ImportStage, MissingFileIsRefusedOnAFirstRun) {
    Fixture f;
    const StageId id = f.declareImport();
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "cannot run");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
}

TEST(ImportStage, AMissingFileFailsBeforeTheOldObjectsAreDiscarded) {
    Fixture f;
    f.write({squareFeature(10, 10), squareFeature(100, 10)});
    const StageId id = f.declareImport();
    StageRunner(*f.workspace, id).run();
    const std::string counters = f.states().counters(id);

    const auto expectPreviousImport = [&] {
        StageRunner runner(*f.workspace, id);
        expectStageError(f, runner, "cannot run");
        EXPECT_EQ(f.status(id), StageStatus::Complete);
        EXPECT_EQ(f.lefts(), (std::vector<int64_t>{10, 100}));
        EXPECT_EQ(f.states().counters(id), counters);
        EXPECT_FALSE(f.journalHolds(EventKind::StageDiscarded));
    };
    fs::remove(fs::u8path(f.geojson));
    expectPreviousImport();
    // A directory in its place opens as a file on some platforms, but cannot be read.
    fs::create_directory(fs::u8path(f.geojson));
    expectPreviousImport();
}

TEST(ImportStage, LabelMaskIsRefusedBeforeAnyWrite) {
    Fixture f;
    StageDefinition def("import");
    def.writesLayer(f.cells).importsFile(ImportKind::LabelMask, f.geojson.c_str());
    const StageId id = f.workspace->stages().declare(def);
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "label mask is not supported");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
}

TEST(ImportStage, ADependentTileStageMayReadTheImportedLayer) {
    testing_support::registerAuxProbe();
    testing_support::resetAuxProbe();
    Fixture f;
    f.write({squareFeature(10, 10), squareFeature(100, 10), squareFeature(200, 10)});
    const StageId imported = f.declareImport();
    StageDefinition probe("probe");
    PipelineSpec spec;
    spec.operation("test.ws.auxProbe", OperationParameters().setString("binding", "cells"));
    probe.readsLayerAsRaster("cells", f.cells, LayerRasterContent::Membership).pipeline(spec);
    const StageId reader = f.workspace->stages().declare(probe);

    EXPECT_THROW(StageRunner(*f.workspace, reader).run(), StageError) << "the import has not run";
    StageRunner(*f.workspace, imported).run();
    StageRunner(*f.workspace, reader).run();
    EXPECT_EQ(f.status(reader), StageStatus::Complete);
    // The probe is per channel, so it counts the raster once for each of the slide's three:
    // three squares of 10 x 10 pixels.
    EXPECT_EQ(testing_support::auxProbeForeground("cells"), 3 * (3 * 10 * 10));

    StageRunner(*f.workspace, imported).run();
    EXPECT_TRUE(f.workspace->stages().isStale(reader));
}
