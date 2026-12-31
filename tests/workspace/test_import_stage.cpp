// Requirements: UR-RES-20, UR-RES-21, UR-RES-19, UR-STG-6, UR-STG-13, UR-EXE-4, UR-EXE-10
// An import stage run by StageRunner: a GeoJSON file's features become the objects of the
// stage's layer, or a label mask's regions do, under the transitions, counters and failure
// handling of a tile stage.
#include "common/temp_path.hpp"
#include "pipeline/test_support/synthetic_scene.hpp"
#include "workspace/support/aux_probe.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/masks/masks.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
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

#include <slideio/slideio/scene.hpp>

#include <gtest/gtest.h>
#include <tiffio.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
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

bool journalHolds(Workspace& workspace, EventKind kind) {
    const EventCursorPtr cursor = workspace.store()->events().subscribe(EventJournal::kFromBeginning);
    while (cursor->next(0)) {
        if (cursor->current().kind() == kind) return true;
    }
    return false;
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

    bool journalHolds(EventKind kind) { return ::journalHolds(*workspace, kind); }

    TempDirectory dir;
    std::string geojson;
    WorkspacePtr workspace;
    LayerId cells;
};

// Runs the runner, expecting a StageError of the stage "import" whose text names the stage,
// the file at `path` and `text`.
void expectStageError(const std::string& path, StageRunner& runner, const std::string& text) {
    try {
        runner.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        const std::string what = e.what();
        EXPECT_STREQ(e.stageName(), "import");
        EXPECT_NE(what.find("stage \"import\""), std::string::npos) << what;
        EXPECT_NE(what.find(path), std::string::npos) << what;
        EXPECT_NE(what.find(text), std::string::npos) << what;
    }
}

void expectStageError(Fixture& f, StageRunner& runner, const std::string& text) {
    expectStageError(f.geojson, runner, text);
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

using MaskValue = std::function<int64_t(int64_t, int64_t)>;

bool inRect(int64_t x, int64_t y, const Rect64& r) {
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

Configuration tiles(int32_t size) {
    return ConfigurationBuilder(Configuration::defaults()).tileSize(size, size).tileSizeFromSlide(false).build();
}

// An imported object: its box and its mask value.
using Region = std::tuple<int64_t, int64_t, int64_t, int64_t, double>;

// A 256 x 192 slide of `levels` levels in a workspace with one layer to import a mask into.
struct MaskFixture {
    static constexpr int32_t kWidth = 256;
    static constexpr int32_t kHeight = 192;

    explicit MaskFixture(int32_t levels = 1, const Configuration& config = tiles(64)) {
        const fs::path slide = testing_support::writeBlobSlide(
            prepareDirectory() / (levels > 1 ? "slide.svs" : "slide.tif"), kWidth, kHeight, levels);
        workspace = Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
        declareLayer();
    }
    // The slide's file is `slide`, but its pixels come from `scene`.
    MaskFixture(const std::function<std::shared_ptr<slideio::Scene>(const std::string&)>& sceneOfFile,
                const Configuration& config) {
        const fs::path slide = testing_support::writeBlobSlide(prepareDirectory() / "slide.tif", kWidth, kHeight, 1);
        workspace = Workspace::create((dir.path() / "ws").u8string().c_str(), sceneOfFile(slide.u8string()),
                                      slide.u8string().c_str(), 0, config);
        declareLayer();
    }
    ~MaskFixture() { workspace->close(); }

    const fs::path& prepareDirectory() {
        fs::create_directories(dir.path());
        mask = (dir.path() / "mask.tif").u8string();
        return dir.path();
    }
    void declareLayer() {
        cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
    }

    void write(const MaskValue& value, DataType type = DataType::UInt16, int32_t width = kWidth,
               int32_t height = kHeight, int32_t channels = 1) {
        testing_support::writeTestMask(fs::u8path(mask), width, height, type, value, channels);
    }

    StageId declare(const std::vector<std::pair<int64_t, std::string>>& labels = {},
                    ImportPolicy policy = ImportPolicy::Strict) {
        StageDefinition def("import");
        def.writesLayer(cells).importsFile(ImportKind::LabelMask, mask.c_str()).importPolicy(policy);
        for (const auto& label : labels) def.labelValue(label.first, label.second.c_str());
        return workspace->stages().declare(def);
    }

    StageStatus status(StageId stage) { return workspace->stages().status(stage); }
    const StageStateReader& states() { return workspace->store()->stageStates(); }
    VocabularyRegistry& vocabulary() { return workspace->store()->vocabulary(); }
    int64_t storedObjects() {
        return workspace->store()->objects().count(
            ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    }

    std::vector<ObjectRecord> objects() {
        std::vector<ObjectRecord> out;
        const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) out.push_back(cursor->current());
        return out;
    }

    // The visible objects, ascending by box.
    std::vector<Region> regions() {
        std::vector<Region> out;
        for (const ObjectRecord& object : objects()) {
            Measurement value;
            EXPECT_TRUE(object.measurements().find("maskValue", value));
            const Rect64 box = object.boundingBox();
            out.emplace_back(box.x, box.y, box.width, box.height, value.value());
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    TempDirectory dir;
    std::string mask;
    WorkspacePtr workspace;
    LayerId cells;
};

// The rings of a polygon, in order.
std::vector<std::vector<std::pair<int64_t, int64_t>>> ringsOf(const Polygon& polygon) {
    std::vector<std::vector<std::pair<int64_t, int64_t>>> out;
    for (int32_t r = 0; r < polygon.ringCount(); ++r) {
        std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(r)));
        polygon.ringPoints(r, points.data(), static_cast<int64_t>(points.size()));
        out.emplace_back();
        for (const Point64& p : points) out.back().emplace_back(p.x, p.y);
    }
    return out;
}

// A one-strip 8-bit greyscale TIFF without a SamplesPerPixel tag, whose default is one
// channel: 7 in the square [10, 20) x [10, 20), 0 elsewhere. writeTestMask sets the tag.
void writeMaskWithoutSamplesPerPixel(const fs::path& file, int32_t width, int32_t height) {
#ifdef _WIN32
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpenW(file.wstring().c_str(), "w"), &TIFFClose);
#else
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(file.c_str(), "w"), &TIFFClose);
#endif
    ASSERT_NE(tif, nullptr);
    TIFF* t = tif.get();
    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(width));
    TIFFSetField(t, TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(height));
    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(8));
    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK));
    TIFFSetField(t, TIFFTAG_PLANARCONFIG, static_cast<uint16_t>(PLANARCONFIG_CONTIG));
    TIFFSetField(t, TIFFTAG_COMPRESSION, static_cast<uint16_t>(COMPRESSION_NONE));
    TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, static_cast<uint32_t>(height));
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    for (int32_t y = 10; y < 20; ++y) {
        std::fill_n(pixels.begin() + static_cast<std::ptrdiff_t>(y) * width + 10, 10, static_cast<uint8_t>(7));
    }
    const auto size = static_cast<tmsize_t>(pixels.size());
    ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, pixels.data(), size), size);
}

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
                 R"("removedObjects":0,"keptWholeObjects":0,"oversizeObjects":0,"mergedObjects":0,)"
                 R"("objectsImported":3,)"
                 R"("labelsRegistered":0,"featuresSkipped":1,"objectsAnnotated":0,"objectsSkipped":0})");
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

TEST(ImportStage, StrictUnknownLabelIsRefusedNamingIt) {
    Fixture f;
    f.vocabulary().setImportPolicy(ImportPolicy::Permissive);  // the stage's Strict decides, not this
    f.write({squareFeature(10, 10, qupathClass("Tumor")), squareFeature(100, 10, qupathClass("my-weird-class"))});
    const StageId id = f.declareImport();
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "'my-weird-class'");  // refused before the run

    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_STREQ(f.states().outcome(id), "");
    EXPECT_EQ(f.storedObjects(), 0);
    EXPECT_EQ(runner.objectsImported(), 0);
    LabelId label;
    EXPECT_FALSE(f.vocabulary().find("my-weird-class", label));
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Permissive) << "the stored policy changed";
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

// Imports the file as written, then runs the stage again over `broken`, which must be refused
// with an error holding `text`, leaving the first import and its stage as they were.
void expectRerunRefused(Fixture& f, ImportPolicy policy, const std::string& broken, const std::string& text) {
    const StageId id = f.declareImport(policy);
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.status(id), StageStatus::Complete);
    const std::vector<int64_t> lefts = f.lefts();
    const std::string outcome = f.states().outcome(id);
    const std::string counters = f.states().counters(id);
    const int32_t labels = f.vocabulary().count();

    writeFile(fs::u8path(f.geojson), broken);
    StageRunner runner(*f.workspace, id);
    expectStageError(f, runner, "cannot run");
    expectStageError(f, runner, text);

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.lefts(), lefts);
    EXPECT_EQ(f.storedObjects(), static_cast<int64_t>(lefts.size()));
    EXPECT_EQ(f.states().outcome(id), outcome);
    EXPECT_EQ(f.states().counters(id), counters);
    EXPECT_EQ(f.vocabulary().count(), labels);
    EXPECT_FALSE(f.journalHolds(EventKind::StageDiscarded));
}

const char* const kTruncatedCollection = R"({"type":"FeatureCollection","features":[{)";

TEST(ImportStage, RerunOnAMalformedFileKeepsTheObjectsAndTheStatus) {
    Fixture f;
    f.write({squareFeature(10, 10), squareFeature(100, 10)});
    expectRerunRefused(f, ImportPolicy::Strict, kTruncatedCollection, "its file cannot be imported");
}

TEST(ImportStage, RerunWithANewUnknownStrictLabelKeepsTheObjectsAndTheStatus) {
    Fixture f;
    f.write({squareFeature(10, 10)});
    expectRerunRefused(f, ImportPolicy::Strict,
                       collection({squareFeature(10, 10, qupathClass("my-weird-class"))}), "'my-weird-class'");
}

TEST(ImportStage, PermissiveRerunOnAMalformedFileKeepsTheObjects) {
    Fixture f;
    f.write({squareFeature(10, 10), squareFeature(100, 10)});
    expectRerunRefused(f, ImportPolicy::Permissive, kTruncatedCollection, "its file cannot be imported");
}

TEST(ImportStage, ACancelledTokenRefusesTheRunBeforeAnythingChanges) {
    CancellationSource source;
    source.cancel();
    const auto expectRefused = [&source](Workspace& workspace, StageId id, const std::string& path) {
        StageRunner runner(workspace, id);
        runner.cancellation(source.token());
        try {
            runner.run();
            FAIL() << "no CancelledError";
        } catch (const CancelledError& e) {
            const std::string what = e.what();
            EXPECT_STREQ(e.stageName(), "import");
            EXPECT_NE(what.find("stage \"import\" was cancelled importing its file"), std::string::npos) << what;
            const size_t at = what.find(path);
            ASSERT_NE(at, std::string::npos) << what;
            EXPECT_EQ(what.find(path, at + path.size()), std::string::npos) << "the path repeats: " << what;
        }
        EXPECT_EQ(workspace.stages().status(id), StageStatus::Complete);
        EXPECT_FALSE(journalHolds(workspace, EventKind::StageDiscarded));
    };

    {
        SCOPED_TRACE("GeoJSON");
        Fixture f;
        f.write({squareFeature(10, 10)});
        const StageId id = f.declareImport();
        StageRunner(*f.workspace, id).run();
        const std::string outcome = f.states().outcome(id);
        const std::string counters = f.states().counters(id);

        f.write({squareFeature(10, 10), squareFeature(100, 10)});
        f.workspace->stages().markStale(id);
        expectRefused(*f.workspace, id, f.geojson);
        EXPECT_EQ(f.lefts(), (std::vector<int64_t>{10}));
        EXPECT_EQ(f.storedObjects(), 1);
        EXPECT_EQ(f.states().outcome(id), outcome);
        EXPECT_EQ(f.states().counters(id), counters);
    }
    {
        SCOPED_TRACE("label mask");
        MaskFixture f;
        f.write([](int64_t x, int64_t) -> int64_t { return x < 50 ? 1 : 0; });
        const StageId id = f.declare();
        StageRunner(*f.workspace, id).run();
        const std::vector<Region> regions = f.regions();

        f.workspace->stages().markStale(id);
        expectRefused(*f.workspace, id, f.mask);
        EXPECT_EQ(f.regions(), regions);
        EXPECT_EQ(f.storedObjects(), 1);
    }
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

TEST(ImportStage, LabelMaskRegionsBecomeObjectsWithMaskValue) {
    // Two touching regions of different values, and a second region of the first's value.
    const MaskValue value = [](int64_t x, int64_t y) -> int64_t {
        if (inRect(x, y, {10, 10, 20, 15})) return 7;
        if (inRect(x, y, {30, 10, 12, 15})) return 100;
        if (inRect(x, y, {200, 150, 56, 42})) return 7;
        return 0;
    };
    const std::vector<Region> expected{{10, 10, 20, 15, 7.0}, {30, 10, 12, 15, 100.0}, {200, 150, 56, 42, 7.0}};
    for (const DataType type : {DataType::Byte, DataType::UInt16, DataType::Int16, DataType::Int32}) {
        SCOPED_TRACE(dataTypeName(type));
        MaskFixture f;
        f.write(value, type);
        const StageId id = f.declare();
        StageRunner runner(*f.workspace, id);
        runner.run();

        EXPECT_EQ(f.status(id), StageStatus::Complete);
        EXPECT_EQ(f.regions(), expected);
        EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.cells), 0);
        EXPECT_EQ(runner.objectsImported(), 3);
        EXPECT_STREQ(f.states().counters(id),
                     R"({"objectsWritten":3,"edgesAsserted":0,"derivedEdges":0,"truncatedObjects":0,"droppedPixels":0,)"
                     R"("removedObjects":0,"keptWholeObjects":0,"oversizeObjects":0,"mergedObjects":0,)"
                     R"("objectsImported":3,)"
                     R"("labelsRegistered":0,"featuresSkipped":0,"objectsAnnotated":0,"objectsSkipped":0})");
    }
}

TEST(ImportStage, MaskWithoutSamplesPerPixelTagImportsAsOneChannel) {
    MaskFixture f;
    writeMaskWithoutSamplesPerPixel(fs::u8path(f.mask), MaskFixture::kWidth, MaskFixture::kHeight);
    const StageId id = f.declare({{7, "Tumor"}});
    StageRunner runner(*f.workspace, id);
    runner.run();

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsImported(), 1);
    EXPECT_EQ(f.regions(), (std::vector<Region>{{10, 10, 10, 10, 7.0}}));
}

TEST(ImportStage, RegionSpanningThreeTilesIsOneObject) {
    // 100 x 40 pixels with a hole and a step, over several tiles of 32.
    const MaskValue value = [](int64_t x, int64_t y) -> int64_t {
        if (inRect(x, y, {60, 40, 10, 5})) return 0;
        if (inRect(x, y, {20, 25, 100, 30}) || inRect(x, y, {20, 55, 37, 10})) return 70000;
        return 0;
    };
    std::vector<std::vector<std::pair<int64_t, int64_t>>> rings[2];
    const int32_t sizes[] = {32, 256};
    for (int i = 0; i < 2; ++i) {
        MaskFixture f(1, tiles(sizes[i]));
        f.write(value, DataType::Int32);
        StageRunner(*f.workspace, f.declare()).run();
        ASSERT_EQ(f.regions(), (std::vector<Region>{{20, 25, 100, 40, 70000.0}})) << "tile size " << sizes[i];
        rings[i] = ringsOf(f.objects().front().geometry());
        EXPECT_EQ(rings[i].size(), 2u);
    }
    EXPECT_EQ(rings[0], rings[1]);
}

TEST(ImportStage, LabelValuesBecomeLabelsAndUnmappedStayUnlabelled) {
    MaskFixture f;
    f.write([](int64_t x, int64_t y) -> int64_t { return y < 20 && x < 200 && x % 40 < 20 ? x / 40 + 1 : 0; });
    // Values 1 to 5 are in the mask; 3 and 5 have no mapping, 9 no pixel.
    const StageId id =
        f.declare({{1, "Tumor"}, {2, "my-class"}, {4, "my-class"}, {9, "tumour"}}, ImportPolicy::Permissive);
    StageRunner runner(*f.workspace, id);
    runner.run();

    LabelId tumour, mine;
    ASSERT_TRUE(f.vocabulary().find("tumour", tumour));
    ASSERT_TRUE(f.vocabulary().find("my-class", mine));
    EXPECT_EQ(f.vocabulary().origin(mine), LabelOrigin::ImportRegistered);
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Strict);
    EXPECT_EQ(runner.objectsImported(), 5);
    EXPECT_EQ(runner.labelsRegistered(), 1);

    const AnnotationStore& notes = f.workspace->store()->annotations();
    std::vector<std::pair<int64_t, int32_t>> labels;  // mask value and label, 0 for none
    for (const ObjectRecord& object : f.objects()) {
        Measurement value;
        ASSERT_TRUE(object.measurements().find("maskValue", value));
        const int32_t count = notes.labelCount(object.id());
        ASSERT_LE(count, 1);
        labels.emplace_back(static_cast<int64_t>(value.value()),
                            count == 0 ? 0 : notes.labelAt(object.id(), 0).value());
        if (count == 1) {
            EXPECT_EQ(notes.labelAssertedBy(object.id(), 0), id);
        }
    }
    std::sort(labels.begin(), labels.end());
    EXPECT_EQ(labels, (std::vector<std::pair<int64_t, int32_t>>{
                          {1, tumour.value()}, {2, mine.value()}, {3, 0}, {4, mine.value()}, {5, 0}}));

    // A re-run replaces the objects and the labels, and finds the label registered.
    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_EQ(again.labelsRegistered(), 0);
    EXPECT_EQ(f.storedObjects(), 5);
    EXPECT_EQ(notes.labelAnnotationCount(), 3);
}

TEST(ImportStage, StrictUnknownMaskLabelIsRefusedNamingIt) {
    MaskFixture f;
    f.vocabulary().setImportPolicy(ImportPolicy::Permissive);  // the stage's Strict decides, not this
    f.write([](int64_t x, int64_t) -> int64_t { return x < 50 ? 1 : 0; });
    const StageId id = f.declare({{1, "my-weird-class"}});
    StageRunner runner(*f.workspace, id);
    expectStageError(f.mask, runner, "cannot run");  // refused before the run
    expectStageError(f.mask, runner, "'my-weird-class'");

    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_STREQ(f.states().outcome(id), "");
    EXPECT_EQ(f.storedObjects(), 0);
    LabelId label;
    EXPECT_FALSE(f.vocabulary().find("my-weird-class", label));
    EXPECT_EQ(f.vocabulary().importPolicy(), ImportPolicy::Permissive) << "the stored policy changed";
}

TEST(ImportStage, MaskRerunWithANewUnknownStrictLabelKeepsTheObjectsAndTheStatus) {
    MaskFixture f;
    f.write([](int64_t x, int64_t y) -> int64_t {
        if (inRect(x, y, {10, 10, 20, 15})) return 7;
        if (inRect(x, y, {100, 10, 20, 15})) return 9;
        return 0;
    });
    const StageId id = f.declare({{7, "Tumor"}});
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.status(id), StageStatus::Complete);
    const std::vector<Region> regions = f.regions();
    ASSERT_EQ(regions.size(), 2u);
    const std::string outcome = f.states().outcome(id);
    const std::string counters = f.states().counters(id);
    const int32_t labels = f.vocabulary().count();
    const int64_t annotations = f.workspace->store()->annotations().labelAnnotationCount();

    // A changed declaration: the stage is stale.
    ASSERT_EQ(f.declare({{7, "Tumor"}, {9, "my-weird-class"}}).value(), id.value());
    ASSERT_TRUE(f.workspace->stages().isStale(id));
    StageRunner runner(*f.workspace, id);
    expectStageError(f.mask, runner, "cannot run");
    expectStageError(f.mask, runner, "'my-weird-class'");

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.regions(), regions);
    EXPECT_EQ(f.storedObjects(), 2);
    EXPECT_EQ(f.states().outcome(id), outcome);
    EXPECT_EQ(f.states().counters(id), counters);
    EXPECT_EQ(f.vocabulary().count(), labels);
    EXPECT_EQ(f.workspace->store()->annotations().labelAnnotationCount(), annotations);
    EXPECT_FALSE(journalHolds(*f.workspace, EventKind::StageDiscarded));
}

TEST(ImportStage, MaskOfNoLevelSizeIsRefusedNamingTheLevels) {
    MaskFixture f(2);
    const MaskValue value = [](int64_t x, int64_t) -> int64_t { return x < 50 ? 1 : 0; };
    f.write(value);
    const StageId id = f.declare();
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.regions().size(), 1u);

    // The refusal of a re-run leaves the previous import as it was.
    f.write(value, DataType::UInt16, 128, 95);
    for (const char* text : {"128 x 95", "256 x 192", "128 x 96"}) {
        StageRunner runner(*f.workspace, id);
        expectStageError(f.mask, runner, text);
    }
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.regions().size(), 1u);
}

TEST(ImportStage, UnusableMasksAreRefusedBeforeAnyWrite) {
    MaskFixture f;
    const StageId id = f.declare();
    const auto expectRefusal = [&](const char* text) {
        SCOPED_TRACE(text);
        StageRunner runner(*f.workspace, id);
        expectStageError(f.mask, runner, "cannot run");
        expectStageError(f.mask, runner, text);
        EXPECT_EQ(f.status(id), StageStatus::Pending);
    };
    const MaskValue one = [](int64_t, int64_t) -> int64_t { return 1; };
    expectRefusal("cannot be opened");  // no file
    writeFile(fs::u8path(f.mask), "not an image");
    expectRefusal("cannot be opened");
    f.write(one, DataType::Byte, MaskFixture::kWidth, MaskFixture::kHeight, 3);
    expectRefusal("3 channels");
    f.write(one, DataType::Float32);
    expectRefusal("Float32");
    // SlideIO itself refuses a TIFF of 64-bit integers. The runner's own refusal is for the
    // drivers that report such samples.
    f.write(one, DataType::Int64);
    expectRefusal("cannot be opened");
    f.write(one, DataType::UInt64);
    expectRefusal("cannot be opened");
}

// The library's own mask file, a pyramidal OME-TIFF, is a mask to import.
TEST(ImportStage, AMaskWrittenByMaskWriterIsImported) {
    MaskFixture f;
    f.mask = (f.dir.path() / "mask.ome.tif").u8string();
    const auto scene = testing_support::makeSyntheticScene(
        {{MaskFixture::kWidth, MaskFixture::kHeight, 0, 0}}, {slideio::DataType::DT_Int32},
        [](int, int64_t x, int64_t y) { return inRect(x, y, {30, 50, 90, 60}) ? 100000.0 : 0.0; });
    MaskWriter(f.mask.c_str()).write(scene, nullptr, CancellationToken());
    StageRunner(*f.workspace, f.declare()).run();
    EXPECT_EQ(f.regions(), (std::vector<Region>{{30, 50, 90, 60, 100000.0}}));
}

TEST(ImportStage, MaskAtLevelOneRunsAtLevelOne) {
    MaskFixture f(2, tiles(32));
    f.write([](int64_t x, int64_t y) -> int64_t { return inRect(x, y, {10, 20, 70, 30}) ? 3 : 0; }, DataType::UInt16,
            128, 96);
    const StageId id = f.declare();
    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.regions(), (std::vector<Region>{{20, 40, 140, 60, 3.0}}));
    EXPECT_EQ(f.workspace->layers().coarsestAnalysisLevel(f.cells), 1);
}

TEST(ImportStage, LabelMaskRunDecodesNoSlidePixels) {
    std::shared_ptr<testing_support::SyntheticSource> source;
    MaskFixture f(
        [&source](const std::string& file) {
            source = std::make_shared<testing_support::SyntheticSource>(
                std::vector<testing_support::SyntheticLevel>{{MaskFixture::kWidth, MaskFixture::kHeight, 64, 64}},
                std::vector<slideio::DataType>(3, slideio::DataType::DT_Byte),
                [](int, int64_t, int64_t) { return 1.0; });
            slideio::SceneMetadata metadata = source->metadata();
            metadata.reportedFilePath = file;
            return slideio::makeScene(source, metadata);
        },
        tiles(64));
    f.write([](int64_t x, int64_t) -> int64_t { return x < 100 ? 1 : 0; });
    const int64_t before = source->readCount();
    StageRunner(*f.workspace, f.declare()).run();
    EXPECT_EQ(f.regions().size(), 1u);
    EXPECT_EQ(source->readCount(), before);
}

TEST(ImportStage, CancelledMaskImportLeavesNothing) {
    MaskFixture f;
    f.write([](int64_t x, int64_t) -> int64_t { return x % 20 < 10 ? 1 : 0; });
    const StageId id = f.declare({{1, "tumour"}});
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).cancellation(source.token());
    EXPECT_THROW(runner.run(), CancelledError);
    EXPECT_EQ(observer.stage, "import");
    EXPECT_EQ(f.status(id), StageStatus::Cancelled);
    EXPECT_EQ(f.storedObjects(), 0);
    EXPECT_EQ(f.workspace->store()->annotations().labelAnnotationCount(), 0);
    EXPECT_EQ(runner.objectsImported(), 0);
}
