// Requirements: UR-API-2, UR-STG-1, UR-STG-4, UR-EXE-4, UR-EXE-10, UR-QA-3, UR-RES-7, UR-RES-8, UR-RES-9, UR-RES-11, UR-SEG-6, UR-SEG-18, UR-STG-8, UR-STG-13, UR-STG-14, UR-SPA-3
#include "algorithm/support/disks_operation.hpp"
#include "run/csv_columns.hpp"
#include "workspace/support/score_rule.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/run/run.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <slideio/core/levelinfo.hpp>
#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <tuple>
#include <vector>

using namespace slideio::processor;
namespace fs = std::filesystem;
namespace ts = slideio::processor::testing_support;

namespace {

std::string pipelineJson(const PipelineSpec& spec) {
    const int32_t length = spec.toJson(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    spec.toJson(&text[0], length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

// A stage record (stageRecordVersion 1); the lists are JSON array contents, the
// restriction and raster JSON values.
std::string record(const std::string& name, const std::string& writes, const std::string& restriction,
                   const std::string& raster, const PipelineSpec& pipeline, const std::string& layerRasters = "") {
    return "{\"stageRecordVersion\":1,\"stage\":\"" + name + "\",\"readsLayers\":[],\"writesLayers\":[" + writes +
           "],\"annotatesLayers\":[],\"restrictToLayer\":" + restriction +
           ",\"readsLayersAsRaster\":[" + layerRasters + "],\"writesRaster\":" + raster +
           ",\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":" + pipelineJson(pipeline) + "}";
}

// Grey, dark pixels foreground, connected components: the nine discs of a blob slide.
PipelineSpec blobChain(double threshold) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", threshold).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

PipelineSpec probChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.gaussian_blur", OperationParameters());
    return spec;
}

const char* kCsv = "nuclei.csv";
const char* kGeoJson = "nuclei.geojson";
const char* kMask = "nuclei-mask.ome.tif";
const char* kProb = "prob.ome.tif";

// The three-stage file: tissue (a built-in segmenter), nuclei restricted to tissue, and
// prob, independent, writing a raster; the four export kinds.
std::string threeStageJson(double tissueThreshold = 128.0) {
    const std::string stages = record("tissue", "\"tissue\"", "null", "null", blobChain(tissueThreshold)) + "," +
                               record("nuclei", "\"nuclei\"", "\"tissue\"", "null", blobChain(128.0)) + "," +
                               record("prob", "", "null", "\"prob\"", probChain());
    return std::string("{\"formatVersion\":1,\"requires\":[],"
                       "\"layers\":[{\"name\":\"tissue\"},{\"name\":\"nuclei\",\"parent\":\"tissue\"}],"
                       "\"rasters\":[{\"name\":\"prob\",\"type\":\"Float32\",\"planes\":1}],"
                       "\"stages\":[") +
           stages +
           "],\"exports\":["
           "{\"kind\":\"csv\",\"file\":\"" + kCsv + "\",\"layer\":\"nuclei\"},"
           "{\"kind\":\"geojson\",\"file\":\"" + kGeoJson + "\",\"layer\":\"nuclei\"},"
           "{\"kind\":\"labelMask\",\"file\":\"" + kMask + "\",\"layer\":\"nuclei\"},"
           "{\"kind\":\"rasterTiff\",\"file\":\"" + kProb + "\",\"raster\":\"prob\"}]}";
}

PipelineFile threeStageFile(double tissueThreshold = 128.0) {
    return PipelineFile::fromJson(threeStageJson(tissueThreshold).c_str());
}

// A blob slide in a temporary directory, with a workspace and an export directory beside it.
struct Fixture {
    Fixture() {
        fs::create_directories(dir.path());
        slide = ts::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
        workspace = (dir.path() / "ws").u8string();
        out = (dir.path() / "out").u8string();
    }
    SlideRunResult run(const PipelineFile& file, const std::string& ws, const std::string& exports,
                       const Configuration& config = Configuration::defaults()) {
        return SlideRun(file, slide.c_str(), 0, ws.c_str(), exports.c_str(), config).run();
    }
    SlideRunResult run(const PipelineFile& file) { return run(file, workspace, out); }

    ts::TempDirectory dir;
    std::string slide;
    std::string workspace;
    std::string out;
};

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int32_t stageIndex(const SlideRunResult& result, const char* name) {
    for (int32_t i = 0; i < result.stageCount(); ++i) {
        if (std::string(result.stageName(i)) == name) return i;
    }
    ADD_FAILURE() << "no stage " << name;
    return 0;
}

bool ran(const SlideRunResult& result, const char* name) { return result.stageRan(stageIndex(result, name)); }

// The objects of a layer: (anchor, bounding box), sorted.
using ObjectKey = std::tuple<int64_t, int64_t, int64_t, int64_t, int64_t>;
std::vector<ObjectKey> objectsOf(Workspace& ws, const char* layerName) {
    LayerId layer;
    EXPECT_TRUE(ws.layers().find(layerName, layer)) << layerName;
    std::vector<ObjectKey> keys;
    const CursorPtr cursor = ws.store()->objects().query(ObjectQuery().layer(layer));
    while (cursor->next()) {
        const Rect64 box = cursor->current().boundingBox();
        keys.emplace_back(cursor->current().id().anchorPacked(), box.x, box.y, box.width, box.height);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

// The text with the store's creation time, the one provenance value two fresh workspaces
// cannot share, blanked: the CSV's "# created_at_unix_ms: <n>" line and the GeoJSON
// provenance's "createdAtUnixMs":<n> member. Everything else must match byte for byte.
std::string withoutCreationTime(const std::string& text) {
    const std::string csv = std::regex_replace(text, std::regex("# created_at_unix_ms: [0-9]+"), "# created_at_unix_ms: 0");
    return std::regex_replace(csv, std::regex("\"createdAtUnixMs\": ?[0-9]+"), "\"createdAtUnixMs\":0");
}

// True for SQLite's WAL-mode sidecars of a store, which any open of it, a read-only one
// included, may create: housekeeping, not data.
bool isSqliteSidecar(const std::string& name) {
    const auto endsWith = [&name](const std::string& suffix) {
        return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    return endsWith("-wal") || endsWith("-shm");
}

// Everything under a directory, by relative path: a file's whole contents, or "<dir>" for
// a directory. SQLite's -wal and -shm sidecars are left out when `withSidecars` is false.
std::map<std::string, std::string> contentsUnder(const fs::path& root, bool withSidecars) {
    std::map<std::string, std::string> contents;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const std::string name = fs::relative(entry.path(), root).u8string();
        if (!withSidecars && isSqliteSidecar(name)) continue;
        contents[name] = entry.is_directory() ? std::string("<dir>") : readFile(entry.path());
    }
    return contents;
}

// Opens a workspace for writing and closes it: the last writer's close checkpoints and
// removes SQLite's sidecars, so the store is left cleanly closed.
void closeCleanly(const std::string& workspace) {
    Workspace::open(workspace.c_str(), Configuration::defaults())->close();
}

// Every stage's stored record, by name.
std::map<std::string, std::string> stageRecords(const std::string& workspace) {
    WorkspacePtr ws = Workspace::openReadOnly(workspace.c_str(), Configuration::defaults());
    std::map<std::string, std::string> records;
    for (int32_t i = 0; i < ws->stages().count(); ++i) {
        const StageId id = ws->stages().at(i);
        records[ws->stages().name(id)] = ws->stages().configuration(id);
    }
    ws->close();
    return records;
}

std::shared_ptr<slideio::Scene> reopen(const fs::path& file) {
    std::shared_ptr<slideio::Slide> slide = slideio::openSlide(file.u8string(), "OMETIFF");
    if (!slide || slide->getNumScenes() != 1) return nullptr;
    return slide->getScene(0);
}

// Cancels its source on the first progress report.
class CancelOnFirstReport : public ProgressObserver {
public:
    explicit CancelOnFirstReport(CancellationSource& source) : source_(source) {}
    void onProgress(const char*, double, int64_t, int64_t) override {
        reports_.fetch_add(1);
        source_.cancel();
    }
    int64_t reports() const { return reports_.load(); }

private:
    CancellationSource& source_;
    std::atomic<int64_t> reports_{0};
};

// Cancels the source on the first report of one stage.
class CancelInStage : public ProgressObserver {
public:
    CancelInStage(CancellationSource& source, const char* stage) : source_(source), stage_(stage) {}
    void onProgress(const char* stageName, double, int64_t, int64_t) override {
        if (stageName != nullptr && stage_ == stageName) source_.cancel();
    }

private:
    CancellationSource& source_;
    const std::string stage_;
};

std::string jsonText(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out + "\"";
}

// A two-stage file: "import", a stage of `kind` reading `path` into the layer "cells" with the
// labels given (the JSON members of "labelValues"), and "blobs", a pipeline stage.
PipelineFile importFile(const std::string& kind, const std::string& path, const std::string& labels = "") {
    const std::string import =
        "{\"stageRecordVersion\":2,\"stage\":\"import\",\"readsLayers\":[],\"writesLayers\":[\"cells\"],"
        "\"annotatesLayers\":[],\"restrictToLayer\":null,\"readsLayersAsRaster\":[],\"writesRaster\":null,"
        "\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":null,\"import\":{\"kind\":\"" + kind + "\",\"path\":" +
        jsonText(path) + ",\"policy\":\"Permissive\",\"labelValues\":{" + labels + "}}}";
    const std::string json = "{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"cells\"},{\"name\":\"blobs\"}],"
                             "\"rasters\":[],\"stages\":[" + import + "," +
                             record("blobs", "\"blobs\"", "null", "null", blobChain(128.0)) + "],\"exports\":[]}";
    return PipelineFile::fromJson(json.c_str());
}

// A label mask of the fixture's slide size with one 10 x 10 region of value 1 per left edge given.
std::string writeSquaresMask(const fs::path& file, const std::vector<int64_t>& lefts) {
    ts::writeTestMask(file, 600, 600, DataType::Byte, [&lefts](int64_t x, int64_t y) -> int64_t {
        for (const int64_t left : lefts) {
            if (x >= left && x < left + 10 && y >= 20 && y < 30) return 1;
        }
        return 0;
    });
    return file.u8string();
}

// The left edges of a layer's objects, ascending.
std::vector<int64_t> leftsOf(const std::string& workspace, const char* layer) {
    const WorkspacePtr ws = Workspace::openReadOnly(workspace.c_str(), Configuration::defaults());
    std::vector<int64_t> lefts;
    for (const ObjectKey& key : objectsOf(*ws, layer)) lefts.push_back(std::get<1>(key));
    ws->close();
    std::sort(lefts.begin(), lefts.end());
    return lefts;
}

} // namespace

TEST(SlideRun, FirstRunRunsEverythingAndExports) {
    Fixture f;
    const SlideRunResult result = f.run(threeStageFile());
    ASSERT_EQ(result.stageCount(), 3);
    EXPECT_STREQ(result.stageName(0), "tissue");
    EXPECT_STREQ(result.stageName(1), "nuclei");
    EXPECT_STREQ(result.stageName(2), "prob");
    for (int32_t i = 0; i < 3; ++i) EXPECT_TRUE(result.stageRan(i)) << result.stageName(i);
    EXPECT_EQ(result.stageObjectsWritten(0), 9);
    EXPECT_EQ(result.stageObjectsWritten(1), 9);
    EXPECT_EQ(result.stageObjectsWritten(2), 0);

    // The same stages run directly with StageRunner in another workspace.
    WorkspacePtr direct = Workspace::create((f.dir.path() / "direct").u8string().c_str(), f.slide.c_str(), 0,
                                            Configuration::defaults());
    const LayerId tissue = direct->layerLifecycle().declareSemantic("tissue", direct->layers().pixelLayer());
    const LayerId nuclei = direct->layerLifecycle().declareSemantic("nuclei", tissue);
    const RasterId prob = direct->store()->rasters().declare(RasterDeclaration("prob", DataType::Float32, 1));
    StageDefinition tissueStage("tissue");
    tissueStage.writesLayer(tissue).pipeline(blobChain(128.0));
    StageDefinition nucleiStage("nuclei");
    nucleiStage.writesLayer(nuclei).restrictToLayer(tissue).pipeline(blobChain(128.0));
    StageDefinition probStage("prob");
    probStage.writesRaster(prob).pipeline(probChain());
    for (const StageDefinition* def : {&tissueStage, &nucleiStage, &probStage}) {
        StageRunner(*direct, direct->stages().declare(*def)).run();
    }

    WorkspacePtr ws = Workspace::openReadOnly(f.workspace.c_str(), Configuration::defaults());
    EXPECT_EQ(objectsOf(*ws, "tissue"), objectsOf(*direct, "tissue"));
    EXPECT_EQ(objectsOf(*ws, "nuclei"), objectsOf(*direct, "nuclei"));
    EXPECT_EQ(objectsOf(*ws, "nuclei").size(), 9u);
    RasterId stored;
    ASSERT_TRUE(ws->store()->rasters().find("prob", stored));
    const int32_t level = ws->store()->rasters().writtenAtLevel(stored);
    const slideio::Size levelSize = ws->scene()->getLevelInfo(level)->getSize();
    const auto sceneRect = ws->scene()->getRect();
    ws->close();
    direct->close();

    ASSERT_EQ(result.exportCount(), 4);
    const char* files[] = {kCsv, kGeoJson, kMask, kProb};
    for (int32_t i = 0; i < 4; ++i) {
        EXPECT_STREQ(result.exportFile(i), files[i]);
        const fs::path path = fs::u8path(f.out) / files[i];
        ASSERT_TRUE(fs::exists(path)) << files[i];
        EXPECT_EQ(static_cast<int64_t>(fs::file_size(path)), result.exportBytes(i)) << files[i];
        EXPECT_GT(result.exportBytes(i), 0) << files[i];
    }

    const std::shared_ptr<slideio::Scene> mask = reopen(fs::u8path(f.out) / kMask);
    ASSERT_NE(mask, nullptr);
    EXPECT_EQ(std::get<2>(mask->getRect()), std::get<2>(sceneRect));
    EXPECT_EQ(std::get<3>(mask->getRect()), std::get<3>(sceneRect));
    const std::shared_ptr<slideio::Scene> raster = reopen(fs::u8path(f.out) / kProb);
    ASSERT_NE(raster, nullptr);
    EXPECT_EQ(std::get<2>(raster->getRect()), levelSize.width);
    EXPECT_EQ(std::get<3>(raster->getRect()), levelSize.height);
}

TEST(SlideRun, SecondRunRunsNothing) {
    Fixture f;
    f.run(threeStageFile());
    const std::string csv = readFile(fs::u8path(f.out) / kCsv);
    const std::string geoJson = readFile(fs::u8path(f.out) / kGeoJson);
    ASSERT_FALSE(csv.empty());
    ASSERT_FALSE(geoJson.empty());

    const SlideRunResult second = f.run(threeStageFile());
    ASSERT_EQ(second.stageCount(), 3);
    for (int32_t i = 0; i < 3; ++i) {
        EXPECT_FALSE(second.stageRan(i)) << second.stageName(i);
        EXPECT_EQ(second.stageObjectsWritten(i), 0);
    }
    EXPECT_EQ(readFile(fs::u8path(f.out) / kCsv), csv);
    EXPECT_EQ(readFile(fs::u8path(f.out) / kGeoJson), geoJson);
}

TEST(SlideRun, ChangedParameterRerunsTheStageAndDependents) {
    Fixture f;
    f.run(threeStageFile(128.0));
    const SlideRunResult second = f.run(threeStageFile(140.0));
    EXPECT_TRUE(ran(second, "tissue"));
    EXPECT_TRUE(ran(second, "nuclei"));
    EXPECT_FALSE(ran(second, "prob"));
}

TEST(SlideRun, RefusesAWorkspaceOfAnotherSlide) {
    Fixture f;
    f.run(threeStageFile());
    const std::string other = ts::writeTestSlide(f.dir.path() / "other.tif", 300, 300).u8string();
    const std::string otherOut = (f.dir.path() / "other-out").u8string();
    const fs::path root = fs::u8path(f.workspace);

    // The records are read first (a read-only open may leave SQLite's sidecars), then the
    // store is closed cleanly and every file and directory snapshotted, sidecars included:
    // the refusal starts from a workspace with no sidecars, so any file it creates other
    // than them shows.
    const std::map<std::string, std::string> records = stageRecords(f.workspace);
    closeCleanly(f.workspace);
    std::map<std::string, std::string> before = contentsUnder(root, true);
    for (const auto& entry : before) EXPECT_FALSE(isSqliteSidecar(entry.first)) << entry.first;
    ASSERT_EQ(before.count("workspace.store"), 1u);

    // Another slide.
    try {
        SlideRun(threeStageFile(), other.c_str(), 0, f.workspace.c_str(), otherOut.c_str(), Configuration::defaults())
            .run();
        ADD_FAILURE() << "a workspace of another slide was accepted";
    } catch (const InvalidArgumentError& e) {
        // The refusal names the workspace it is about and the slide given to the run (paths in
        // diagnostics, 2026-11-23).
        EXPECT_EQ(std::string(e.what()), "SlideRun: the workspace (" + f.workspace +
                                             ") belongs to another slide or scene than the slide (" + other +
                                             "), scene 0");
    }
    // Every file but the sidecars, and every directory, is as it was, with the same bytes.
    EXPECT_EQ(contentsUnder(root, false), before);
    EXPECT_EQ(stageRecords(f.workspace), records);
    EXPECT_FALSE(fs::exists(fs::u8path(otherOut)));

    // The same slide, another scene. No test slide has two scenes, so the scene asked for
    // is one this slide lacks; the workspace's recorded scene index differs all the same.
    closeCleanly(f.workspace);
    before = contentsUnder(root, true);
    for (const auto& entry : before) EXPECT_FALSE(isSqliteSidecar(entry.first)) << entry.first;
    EXPECT_THROW(SlideRun(threeStageFile(), f.slide.c_str(), 1, f.workspace.c_str(), otherOut.c_str(),
                          Configuration::defaults())
                     .run(),
                 InvalidArgumentError);
    EXPECT_EQ(contentsUnder(root, false), before);
    EXPECT_EQ(stageRecords(f.workspace), records);
    EXPECT_FALSE(fs::exists(fs::u8path(otherOut)));
}

TEST(SlideRun, UnregisteredOperationFailsFirst) {
    Fixture f;
    PipelineSpec missing = blobChain(128.0);
    missing.operation("test.run.no_such_operation", OperationParameters());
    const std::string json = std::string("{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"tissue\"}],"
                                         "\"rasters\":[],\"stages\":[") +
                             record("tissue", "\"tissue\"", "null", "null", missing) +
                             "],\"exports\":[{\"kind\":\"csv\",\"file\":\"t.csv\",\"layer\":\"tissue\"}]}";
    try {
        f.run(PipelineFile::fromJson(json.c_str()));
        ADD_FAILURE() << "an unregistered operation was accepted";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("test.run.no_such_operation"), std::string::npos) << e.what();
    }
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
    EXPECT_FALSE(fs::exists(fs::u8path(f.out)));
}

TEST(SlideRun, CancelledRunLeavesNoPartialFiles) {
    Fixture f;
    f.run(threeStageFile());
    const std::string geoJson = readFile(fs::u8path(f.out) / kGeoJson);
    ASSERT_FALSE(geoJson.empty());

    // Every stage is current, so the first progress report comes from the exports.
    CancellationSource source;
    CancelOnFirstReport observer(source);
    SlideRun run(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    run.progress(&observer).cancellation(source.token());
    EXPECT_THROW(run.run(), CancelledError);
    EXPECT_GT(observer.reports(), 0);

    for (const auto& entry : fs::directory_iterator(fs::u8path(f.out))) {
        const std::string name = entry.path().filename().u8string();
        EXPECT_EQ(name.find(".partial"), std::string::npos) << name;
    }
    for (const char* file : {kCsv, kGeoJson, kMask, kProb}) {
        EXPECT_TRUE(fs::exists(fs::u8path(f.out) / file)) << file;
    }
    EXPECT_EQ(readFile(fs::u8path(f.out) / kGeoJson), geoJson);
}

TEST(SlideRun, CancelledRunLeavesTheStageCancelled) {
    Fixture f;
    CancellationSource source;
    CancelInStage observer(source, "nuclei");
    SlideRun run(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    run.progress(&observer).cancellation(source.token());
    try {
        run.run();
        ADD_FAILURE() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "nuclei");
    }

    const WorkspacePtr workspace = Workspace::openReadOnly(f.workspace.c_str(), Configuration::defaults());
    const auto statusOf = [&workspace](const char* name) {
        StageId id;
        EXPECT_TRUE(workspace->stages().find(name, id)) << name;
        return workspace->stages().status(id);
    };
    EXPECT_EQ(statusOf("tissue"), StageStatus::Complete);
    EXPECT_EQ(statusOf("nuclei"), StageStatus::Cancelled);
    EXPECT_EQ(statusOf("prob"), StageStatus::Pending);
    workspace->close();
}

// Two single-stage files over the strip slide: Drop at a spacing of 8 drops 282 of its 300 pixels, a
// Fail stage that passes drops none.
TEST(SlideRun, ReportsDroppedPixelsPerStage) {
    const auto run = [](WatershedUnreached behaviour, int32_t spacing) {
        Fixture f;
        f.slide = ts::writeStripSlide(f.dir.path() / "strip.tif", 600, 600).u8string();
        PipelineSpec pipeline;
        pipeline.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
        pipeline.then(makeWatershed(WatershedParameters()
                                        .minimumMarkerDistancePx(2)
                                        .maximumMarkerSpacingPx(spacing)
                                        .unreachedForeground(behaviour)));
        const std::string json = std::string("{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"cells\"}],"
                                             "\"rasters\":[],\"stages\":[") +
                                 record("ws", "\"cells\"", "null", "null", pipeline) + "],\"exports\":[]}";
        return f.run(PipelineFile::fromJson(json.c_str()));
    };
    const SlideRunResult dropping = run(WatershedUnreached::Drop, 8);
    ASSERT_EQ(dropping.stageCount(), 1);
    EXPECT_EQ(dropping.stageDroppedPixels(0), 282);
    EXPECT_EQ(dropping.stageTruncatedObjects(0), 0);
    EXPECT_THROW(dropping.stageDroppedPixels(1), InvalidArgumentError);
    // A stage that refines nothing counts no refinement.
    EXPECT_EQ(dropping.stageRemovedObjects(0), 0);
    EXPECT_EQ(dropping.stageKeptWholeObjects(0), 0);
    EXPECT_EQ(dropping.stageOversizeObjects(0), 0);
    EXPECT_EQ(dropping.stageMergedObjects(0), 0);
    EXPECT_THROW(dropping.stageRemovedObjects(1), InvalidArgumentError);
    EXPECT_THROW(dropping.stageKeptWholeObjects(1), InvalidArgumentError);
    EXPECT_THROW(dropping.stageOversizeObjects(1), InvalidArgumentError);
    EXPECT_THROW(dropping.stageMergedObjects(1), InvalidArgumentError);

    const SlideRunResult failing = run(WatershedUnreached::Fail, 200);
    ASSERT_EQ(failing.stageCount(), 1);
    EXPECT_EQ(failing.stageDroppedPixels(0), 0);
}

// The clump slide over-segmented, each of its three clumps in two touching objects, then the
// touching objects merged: the second stage alone counts merged objects.
TEST(SlideRun, ReportsMergedObjectsPerStage) {
    Fixture f;
    f.slide = ts::writeClumpSlide(f.dir.path() / "clumps.tif", 400, 400).u8string();
    const OperationParameters grey = OperationParameters().setString("from", "Rgb").setString("to", "Grey");
    PipelineSpec halves;
    halves.operation("pixel.colour_convert", grey);
    halves.operation("pixel.threshold_fixed", OperationParameters().setDouble("value", 50.0));
    halves.operation("pixel.distance_transform", OperationParameters().setInt("maximumDistancePx", 16));
    halves.operation("segment.watershed", OperationParameters().setInt("minimumMarkerDistancePx", 3));
    PipelineSpec merge;
    merge.operation("pixel.colour_convert", grey);
    merge.then(makeRefineObjects(
        RefineObjectsParameters().auxiliaryName("all").addAction(RefineAction().select("all").mergeDistancePx(0))));
    const std::string json =
        "{\"formatVersion\":1,\"requires\":[],"
        "\"layers\":[{\"name\":\"halves\",\"kind\":\"primitive\"},{\"name\":\"whole\"}],"
        "\"rasters\":[],\"stages\":[" +
        record("halves", "\"halves\"", "null", "null", halves) + "," +
        record("merge", "\"whole\"", "null", "null", merge,
               "{\"binding\":\"all\",\"layer\":\"halves\",\"content\":\"ObjectAnchor\"}") +
        "],\"exports\":[]}";
    const SlideRunResult result = f.run(PipelineFile::fromJson(json.c_str()));
    ASSERT_EQ(result.stageCount(), 2);
    EXPECT_EQ(result.stageMergedObjects(stageIndex(result, "halves")), 0);
    const int32_t merging = stageIndex(result, "merge");
    EXPECT_EQ(result.stageMergedObjects(merging), 3);
    EXPECT_EQ(result.stageRemovedObjects(merging), 0);
    EXPECT_EQ(result.stageKeptWholeObjects(merging), 0);
    EXPECT_EQ(result.stageOversizeObjects(merging), 0);
}

TEST(SlideRun, ReportsTruncatedObjects) {
    ts::registerDisksOperation();
    Fixture f;
    // Halo 4 and disks of radius 20: one inside a tile, one across the seam x = 200, whose
    // owning tile sees only 4 pixels past the seam.
    ts::DisksSpec spec;
    spec.halo = 4;
    spec.disks = {{100.0, 100.0, 20.0, 0.0}, {200.0, 300.0, 20.0, 0.0}};
    PipelineSpec pipeline;
    pipeline.operation("test.disks", ts::disksParameters(spec));
    const std::string json = std::string("{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"cells\"}],"
                                         "\"rasters\":[],\"stages\":[") +
                             record("disks", "\"cells\"", "null", "null", pipeline) + "],\"exports\":[]}";
    const Configuration config =
        ConfigurationBuilder().tileSize(200, 200).tileSizeFromSlide(false).workerCount(2).build();
    const SlideRunResult result = f.run(PipelineFile::fromJson(json.c_str()), f.workspace, f.out, config);
    ASSERT_EQ(result.stageCount(), 1);
    EXPECT_TRUE(result.stageRan(0));
    EXPECT_GT(result.stageTruncatedObjects(0), 0);
    EXPECT_EQ(result.exportCount(), 0);
}

// UR-QA-3 across two fresh workspaces. The exports carry the store's provenance, whose
// creation time differs between two workspaces made at different moments; it is the one
// value blanked before the byte comparison (see withoutCreationTime).
TEST(SlideRun, ExportsAreDeterministic) {
    Fixture f;
    const std::string otherWorkspace = (f.dir.path() / "ws2").u8string();
    const std::string otherOut = (f.dir.path() / "out2").u8string();
    f.run(threeStageFile());
    f.run(threeStageFile(), otherWorkspace, otherOut);
    for (const char* file : {kCsv, kGeoJson}) {
        const std::string first = withoutCreationTime(readFile(fs::u8path(f.out) / file));
        ASSERT_FALSE(first.empty()) << file;
        EXPECT_EQ(withoutCreationTime(readFile(fs::u8path(otherOut) / file)), first) << file;
    }
}

// No export carries the slide's path, absolute or as given, or its file name: CSV and
// GeoJSON write the run's slide id (empty by default) in place of the store's, and the
// TIFF exports carry no identifier at all.
TEST(SlideRun, ExportsCarryNoSlidePath) {
    Fixture f;
    const fs::path slide = fs::u8path(f.slide);
    const std::vector<std::string> forbidden = {f.slide, fs::absolute(slide).u8string(),
                                                fs::absolute(slide).generic_u8string(),
                                                slide.filename().u8string()};
    const std::string namedOut = (f.dir.path() / "named-out").u8string();
    f.run(threeStageFile());
    SlideRun(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), namedOut.c_str(), Configuration::defaults())
        .slideId("study-17")
        .run();

    for (const std::string& directory : {f.out, namedOut}) {
        int32_t files = 0;
        for (const auto& entry : fs::directory_iterator(fs::u8path(directory))) {
            ++files;
            const std::string bytes = readFile(entry.path());
            for (const std::string& text : forbidden) {
                EXPECT_EQ(bytes.find(text), std::string::npos) << entry.path().filename().u8string();
            }
        }
        EXPECT_EQ(files, 4);
    }
    EXPECT_NE(readFile(fs::u8path(f.out) / kCsv).find("# slide_id: \n"), std::string::npos);
    EXPECT_NE(readFile(fs::u8path(f.out) / kGeoJson).find("\"slideId\":\"\""), std::string::npos);
    EXPECT_NE(readFile(fs::u8path(namedOut) / kCsv).find("# slide_id: study-17\n"), std::string::npos);
    EXPECT_NE(readFile(fs::u8path(namedOut) / kGeoJson).find("\"slideId\":\"study-17\""), std::string::npos);
}

// A slide that has moved or been deleted since the workspace was made: each error names the
// file it is about by its path (paths in diagnostics, 2026-11-23). The workspace's binding is
// read from its store alone, so a run naming the old path is told the slide cannot be found
// (IoError, naming that path), and a run naming the new path is refused as another slide (the
// recorded one no longer exists to compare), naming the workspace. A run with no workspace
// yet names the missing slide and passes SlideIO's text through, which names it too.
TEST(SlideRun, AMovedSlideNamesItsPath) {
    Fixture f;
    f.run(threeStageFile());
    const fs::path slide = fs::u8path(f.slide);
    const fs::path moved = slide.parent_path() / "moved-slide.tif";
    closeCleanly(f.workspace);
    fs::rename(slide, moved);

    // The error's text, prefixed "IoError: " for an IoError; `path` must be in it.
    const auto expectPath = [&](const std::function<void()>& action, const std::string& path,
                                const char* label) -> std::string {
        try {
            action();
            ADD_FAILURE() << label << " did not throw";
        } catch (const std::exception& e) {
            const std::string message = e.what();
            EXPECT_NE(message.find("slide"), std::string::npos) << label << ": " << message;
            EXPECT_NE(message.find(path), std::string::npos) << label << ": " << message;
            return (dynamic_cast<const IoError*>(&e) != nullptr ? "IoError: " : "") + message;
        }
        return std::string();
    };
    // The workspace is there and the run names the recorded slide, which is gone.
    EXPECT_EQ(expectPath([&] { f.run(threeStageFile()); }, f.slide, "an existing workspace whose slide moved"),
              "IoError: SlideRun: the slide cannot be found (" + f.slide + ")");
    // The run names the slide where it now is: the recorded slide is missing, so it is not this one.
    const std::string movedText = moved.u8string();
    EXPECT_EQ(expectPath(
                  [&] {
                      SlideRun(threeStageFile(), movedText.c_str(), 0, f.workspace.c_str(), f.out.c_str(),
                               Configuration::defaults())
                          .run();
                  },
                  f.workspace, "an existing workspace run on the moved slide"),
              "SlideRun: the workspace (" + f.workspace + ") belongs to another slide or scene than the slide (" +
                  movedText + "), scene 0");
    // No workspace yet, and the slide named for the run is missing: the message names it, and
    // SlideIO's own text, unaltered, follows as the cause, naming it too.
    const std::string fresh = (f.dir.path() / "fresh-ws").u8string();
    const std::string message = expectPath([&] { f.run(threeStageFile(), fresh, f.out); }, f.slide, "a missing slide");
    const std::string lead = "IoError: Workspace::create: cannot open the slide (" + f.slide + "); cause: ";
    EXPECT_EQ(message.rfind(lead, 0), 0u) << message;
    EXPECT_NE(message.find(f.slide, lead.size()), std::string::npos) << message;
}

namespace {

constexpr double kSlideMicrons = 25400.0 / 72.0;

// The exported CSV's area column is the stored pixel area times areaScale (um2 per pixel).
void expectCsvScale(const Fixture& f, double areaScale) {
    const WorkspacePtr ws = Workspace::openReadOnly(f.workspace.c_str(), Configuration::defaults());
    ts::expectCsvAreasScaled(fs::u8path(f.out) / kCsv, *ws, "nuclei", areaScale);
    ws->close();
}

// A fixture whose slide is 72 dpi (the Fixture's own has no resolution).
struct CalibratedFixture : Fixture {
    CalibratedFixture() { slide = ts::writeBlobSlide(dir.path() / "dpi.tif", 600, 600, 1, 72.0).u8string(); }
};

} // namespace

TEST(SlideRun, PixelSizeOverrideApplied) {
    Fixture f;
    SlideRun run(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    run.pixelSizeMicrons(0.25);
    run.run();
    expectCsvScale(f, 0.0625);
}

TEST(SlideRun, UseSlidePixelSizeClears) {
    CalibratedFixture f;
    {
        SlideRun first(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(),
                       Configuration::defaults());
        first.pixelSizeMicrons(0.25);
        first.run();
    }
    expectCsvScale(f, 0.0625);
    SlideRun second(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(),
                    Configuration::defaults());
    second.pixelSizeMicrons(0.5).useSlidePixelSize();
    const SlideRunResult result = second.run();
    EXPECT_TRUE(ran(result, "tissue"));
    EXPECT_TRUE(ran(result, "nuclei"));
    expectCsvScale(f, kSlideMicrons * kSlideMicrons);
}

TEST(SlideRun, LastPixelSizeCallWins) {
    Fixture f;
    SlideRun run(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    run.useSlidePixelSize().pixelSizeMicrons(0.25);
    run.run();
    expectCsvScale(f, 0.0625);
}

TEST(SlideRun, InvalidPixelSizeRefused) {
    Fixture f;
    SlideRun run(threeStageFile(), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    const auto messageOf = [&run](double value) {
        try {
            run.pixelSizeMicrons(value);
        } catch (const InvalidArgumentError& e) {
            return std::string(e.what());
        }
        ADD_FAILURE() << "expected InvalidArgumentError";
        return std::string();
    };
    // The message names the rejected value after "got ".
    EXPECT_NE(messageOf(0.0).find("got 0"), std::string::npos);
    EXPECT_NE(messageOf(-1.5).find("got -1.5"), std::string::npos);
    EXPECT_NE(messageOf(std::numeric_limits<double>::quiet_NaN()).find("got nan"), std::string::npos);
    EXPECT_NE(messageOf(std::numeric_limits<double>::infinity()).find("got inf"), std::string::npos);
    // Nothing was created by the refusals.
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, ImportStageRunsFromAFile) {
    Fixture f;
    const fs::path geojson = f.dir.path() / "cells.geojson";
    std::ofstream(geojson, std::ios::binary)
        << R"({"type":"FeatureCollection","features":[)"
           R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[10,10],[20,10],[20,20],[10,20],[10,10]]]},"properties":{}},)"
           R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[50,10],[60,10],[60,20],[50,20],[50,10]]]},"properties":{}}]})";
    const PipelineFile file = importFile("GeoJson", geojson.u8string());
    const SlideRunResult first = f.run(file);
    ASSERT_EQ(first.stageCount(), 2);
    EXPECT_TRUE(ran(first, "import"));
    EXPECT_EQ(first.stageObjectsImported(0), 2);
    EXPECT_EQ(first.stageObjectsWritten(0), 2);
    // A stage with a pipeline writes objects and imports none.
    EXPECT_EQ(first.stageObjectsWritten(1), 9);
    EXPECT_EQ(first.stageObjectsImported(1), 0);
    EXPECT_THROW(first.stageObjectsImported(2), InvalidArgumentError);
    // Unclassified squares register no label and nothing is skipped; a pipeline stage has neither.
    for (int32_t i = 0; i < 2; ++i) {
        EXPECT_EQ(first.stageLabelsRegistered(i), 0) << i;
        EXPECT_EQ(first.stageFeaturesSkipped(i), 0) << i;
    }
    EXPECT_THROW(first.stageLabelsRegistered(2), InvalidArgumentError);
    EXPECT_THROW(first.stageFeaturesSkipped(2), InvalidArgumentError);
    EXPECT_EQ(leftsOf(f.workspace, "cells"), (std::vector<int64_t>{10, 50}));

    const SlideRunResult second = f.run(file);
    EXPECT_FALSE(ran(second, "import"));
    EXPECT_EQ(second.stageObjectsImported(0), 0);

    // Two points are skipped; the Permissive stage registers the square's new class.
    const fs::path mixed = f.dir.path() / "mixed.geojson";
    std::ofstream(mixed, std::ios::binary)
        << R"({"type":"FeatureCollection","features":[)"
           R"({"type":"Feature","geometry":{"type":"Point","coordinates":[5,5]},"properties":{}},)"
           R"({"type":"Feature","geometry":{"type":"Point","coordinates":[6,6]},"properties":{}},)"
           R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[10,10],[20,10],[20,20],[10,20],[10,10]]]},"properties":{"classification":{"name":"unseen class"}}}]})";
    const SlideRunResult third =
        f.run(importFile("GeoJson", mixed.u8string()), (f.dir.path() / "ws-mixed").u8string(), f.out);
    EXPECT_EQ(third.stageObjectsImported(0), 1);
    EXPECT_EQ(third.stageFeaturesSkipped(0), 2);
    EXPECT_EQ(third.stageLabelsRegistered(0), 1);
    EXPECT_EQ(third.stageFeaturesSkipped(1), 0);
    EXPECT_EQ(third.stageLabelsRegistered(1), 0);
}

// A file of two stages: "import", reading `path` into the layer "cells", and `stage`, an object
// stage running `rule` over that layer. `written` is the object stage's writesRaster, a JSON
// value, and `rasters` the file's raster declarations, JSON array contents.
PipelineFile objectStageFile(const std::string& path, const std::string& rule, const std::string& stage = "flag",
                             const std::string& written = "null", const std::string& rasters = "") {
    const auto common = [](const std::string& raster) {
        return "\"restrictToLayer\":null,\"readsLayersAsRaster\":[],\"writesRaster\":" + raster +
               ",\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":null,";
    };
    const std::string import =
        "{\"stageRecordVersion\":2,\"stage\":\"import\",\"readsLayers\":[],\"writesLayers\":[\"cells\"],"
        "\"annotatesLayers\":[]," + common("null") + "\"import\":{\"kind\":\"GeoJson\",\"path\":" + jsonText(path) +
        ",\"policy\":\"Strict\",\"labelValues\":{}}}";
    const std::string object =
        "{\"stageRecordVersion\":3,\"stage\":\"" + stage + "\",\"readsLayers\":[],\"writesLayers\":[],"
        "\"annotatesLayers\":[]," + common(written) +
        "\"selectsObjects\":{\"layer\":\"cells\"},\"objectRule\":" + rule +
        "}";
    return PipelineFile::fromJson(("{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"cells\"}],"
                                   "\"rasters\":[" + rasters + "],\"stages\":[" + import + "," + object +
                                   "],\"exports\":[]}")
                                      .c_str());
}

TEST(SlideRun, ObjectStageCountersAppearOnTheResult) {
    ts::registerScoreFlagRule();
    Fixture f;
    const fs::path geojson = f.dir.path() / "cells.geojson";
    {
        std::ofstream out(geojson, std::ios::binary);
        out << R"({"type":"FeatureCollection","features":[)";
        for (int i = 0; i < 9; ++i) {
            const int x0 = 10 + 50 * i, x1 = x0 + 10;
            out << (i == 0 ? "" : ",") << R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[)" << x0
                << ",10],[" << x1 << ",10],[" << x1 << ",20],[" << x0 << ",20],[" << x0
                << R"(,10]]]},"properties":{"measurements.score":0.)" << i + 1 << "}}";
        }
        out << "]}";
    }
    const PipelineFile file = objectStageFile(
        geojson.u8string(), R"({"name":"object.test.flag","parameters":{"label":"test-positive","threshold":0.45}})");
    const SlideRunResult first = f.run(file);
    ASSERT_EQ(first.stageCount(), 2);
    EXPECT_TRUE(ran(first, "import"));
    EXPECT_TRUE(ran(first, "flag"));
    EXPECT_EQ(first.stageObjectsAnnotated(1), 5);
    EXPECT_EQ(first.stageObjectsSkipped(1), 4);
    EXPECT_EQ(first.stageLabelsRegistered(1), 1);
    EXPECT_EQ(first.stageObjectsWritten(1), 0);
    EXPECT_EQ(first.stageObjectsAnnotated(0), 0);
    EXPECT_EQ(first.stageObjectsSkipped(0), 0);
    EXPECT_THROW(first.stageObjectsAnnotated(2), InvalidArgumentError);
    EXPECT_THROW(first.stageObjectsSkipped(-1), InvalidArgumentError);

    // Current, the stage does not run again and counts nothing.
    const SlideRunResult second = f.run(file);
    EXPECT_FALSE(ran(second, "flag"));
    EXPECT_EQ(second.stageObjectsAnnotated(1), 0);
}

TEST(SlideRun, DensityStageWritesItsRaster) {
    Fixture f;
    const fs::path geojson = f.dir.path() / "cells.geojson";
    std::ofstream(geojson, std::ios::binary)
        << R"({"type":"FeatureCollection","features":[)"
           R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[10,10],[20,10],[20,20],[10,20],[10,10]]]},"properties":{}},)"
           R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[50,10],[60,10],[60,20],[50,20],[50,10]]]},"properties":{}}]})";
    const std::string import =
        "{\"stageRecordVersion\":2,\"stage\":\"import\",\"readsLayers\":[],\"writesLayers\":[\"cells\"],"
        "\"annotatesLayers\":[],\"restrictToLayer\":null,\"readsLayersAsRaster\":[],\"writesRaster\":null,"
        "\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":null,\"import\":{\"kind\":\"GeoJson\",\"path\":" +
        jsonText(geojson.u8string()) + ",\"policy\":\"Strict\",\"labelValues\":{}}}";
    const std::string density =
        "{\"stageRecordVersion\":3,\"stage\":\"density\",\"readsLayers\":[],\"writesLayers\":[],"
        "\"annotatesLayers\":[],\"restrictToLayer\":null,\"readsLayersAsRaster\":[],\"writesRaster\":\"density\","
        "\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":null,\"selectsObjects\":{\"layer\":\"cells\"},"
        "\"objectRule\":{\"name\":\"object.density\",\"parameters\":{\"cellSizePx\":100}}}";
    const PipelineFile file = PipelineFile::fromJson(
        ("{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"cells\"}],"
         "\"rasters\":[{\"name\":\"density\",\"type\":\"Float64\",\"planes\":1}],\"stages\":[" +
         import + "," + density + "],\"exports\":[]}")
            .c_str());

    const SlideRunResult result = f.run(file);
    ASSERT_EQ(result.stageCount(), 2);
    EXPECT_TRUE(ran(result, "density"));
    EXPECT_EQ(result.stageObjectsAnnotated(1), 2);

    WorkspacePtr ws = Workspace::openReadOnly(f.workspace.c_str(), Configuration::defaults());
    RasterId stored;
    ASSERT_TRUE(ws->store()->rasters().find("density", stored));
    EXPECT_TRUE(ws->store()->rasters().isPopulated(stored));
    // The 600 x 600 slide in cells of 100 pixels: both squares are in cell (0, 0).
    std::vector<double> samples(36, -1.0);
    const BlockPlane plane{samples.data(), DataType::Float64, 6 * static_cast<int64_t>(sizeof(double)), 0};
    BlockView view(6, 6, Rect64{0, 0, 600, 600}, 0, &plane, 1);
    ws->store()->rasters().sourceFor(stored)->fillTile(view);
    std::vector<double> expected(36, 0.0);
    expected[0] = 2.0;
    EXPECT_EQ(samples, expected);
    ws->close();
}

// Checked before the workspace is created, as an operation is.
TEST(SlideRun, UnusableObjectRuleFailsFirst) {
    ts::registerScoreFlagRule();
    Fixture f;
    const auto messageOf = [&f](const std::string& rule) {
        try {
            f.run(objectStageFile("none.geojson", rule));
        } catch (const InvalidArgumentError& e) {
            return std::string(e.what());
        }
        ADD_FAILURE() << "expected InvalidArgumentError";
        return std::string();
    };
    const std::string unknown = messageOf(R"({"name":"object.test.unknown","parameters":{}})");
    EXPECT_NE(unknown.find("stage 'flag' uses the object rule 'object.test.unknown', which is not registered"),
              std::string::npos)
        << unknown;
    const std::string missing = messageOf(R"({"name":"object.test.flag","parameters":{}})");
    EXPECT_NE(missing.find("the parameter 'label' is missing"), std::string::npos) << missing;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

// The values of a rule are checked before the workspace is created, not once the stages before it ran.
TEST(SlideRun, UnusableRuleValuesFailFirst) {
    Fixture f;
    const PipelineFile file = objectStageFile(
        "none.geojson", R"({"name":"object.threshold_classes","parameters":{"measurement":"score",)"
                        R"("cutoffs":[0.65,0.35],"classes":["low","mid","high"]}})");
    try {
        f.run(file);
        ADD_FAILURE() << "unsorted cut-offs were accepted";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("object.threshold_classes: parameter 'cutoffs' must be finite and "
                                             "strictly ascending"),
                  std::string::npos)
            << e.what();
    }
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

// The message of the InvalidArgumentError that running `file` on `f` throws; when `stage` is
// given, the error also names that stage.
std::string refusalOf(Fixture& f, const PipelineFile& file, const char* stage = nullptr) {
    try {
        f.run(file);
    } catch (const InvalidArgumentError& e) {
        if (stage != nullptr) {
            EXPECT_STREQ(e.stageName(), stage);
        }
        return e.what();
    }
    ADD_FAILURE() << "expected InvalidArgumentError";
    return std::string();
}

TEST(SlideRun, AStageWritingARasterItsRuleDoesNotIsRefusedFirst) {
    ts::registerScoreFlagRule();
    Fixture f;
    const std::string message = refusalOf(
        f, objectStageFile("none.geojson", R"({"name":"object.test.flag","parameters":{"label":"positive"}})", "flag",
                           "\"r\"", R"({"name":"r","type":"Float64","planes":1})"),
        "flag");
    EXPECT_NE(message.find("stage 'flag' writes the raster 'r', which its object rule 'object.test.flag' does not "
                           "write"),
              std::string::npos)
        << message;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, ARuleWritingARasterTheStageDoesNotDeclareIsRefusedFirst) {
    ts::registerRasterTestRule();
    Fixture f;
    const std::string message = refusalOf(
        f, objectStageFile("none.geojson", R"({"name":"object.test.raster","parameters":{}})", "raster"), "raster");
    EXPECT_NE(message.find("stage 'raster' uses the object rule 'object.test.raster', which writes a raster the "
                           "stage does not declare with writesRaster"),
              std::string::npos)
        << message;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, ARasterOfAnotherFormatIsRefusedFirst) {
    ts::registerRasterTestRule();
    Fixture f;
    const std::string message = refusalOf(
        f, objectStageFile("none.geojson", R"({"name":"object.test.raster","parameters":{}})", "raster", "\"r\"",
                           R"({"name":"r","type":"Int32","planes":1})"),
        "raster");
    EXPECT_NE(message.find("stage 'raster' writes the raster 'r' of type Int32 with 1 plane; its object rule "
                           "'object.test.raster' writes Float64 with 1 plane"),
              std::string::npos)
        << message;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, APlaneCountMismatchIsRefusedFirst) {
    ts::registerRasterTestRule();
    Fixture f;
    const std::string message = refusalOf(
        f, objectStageFile("none.geojson", R"({"name":"object.test.raster","parameters":{}})", "raster", "\"r\"",
                           R"({"name":"r","type":"Float64","planes":2})"),
        "raster");
    EXPECT_NE(message.find("stage 'raster' writes the raster 'r' of type Float64 with 2 planes; its object rule "
                           "'object.test.raster' writes Float64 with 1 plane"),
              std::string::npos)
        << message;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

// A rule that cannot be built is reported before its raster is looked at.
TEST(SlideRun, ABadRuleParameterIsRefusedBeforeTheRasterCheck) {
    ts::registerScoreFlagRule();
    Fixture f;
    const std::string message = refusalOf(
        f, objectStageFile("none.geojson", R"({"name":"object.test.flag","parameters":{}})", "flag", "\"r\"",
                           R"({"name":"r","type":"Float64","planes":1})"));
    EXPECT_NE(message.find("the parameter 'label' is missing"), std::string::npos) << message;
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, ARuleInAPipelineIsRefusedByItsKind) {
    Fixture f;
    PipelineSpec pipeline = blobChain(128.0);
    pipeline.operation("object.threshold_classes", OperationParameters());
    const std::string json = "{\"formatVersion\":1,\"requires\":[],\"layers\":[{\"name\":\"tissue\"}],\"rasters\":[],"
                             "\"stages\":[" +
                             record("tissue", "\"tissue\"", "null", "null", pipeline) + "],\"exports\":[]}";
    try {
        f.run(PipelineFile::fromJson(json.c_str()));
        ADD_FAILURE() << "an object rule was accepted as an operation";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("stage 'tissue' uses the operation 'object.threshold_classes', which is "
                                             "an object rule, not an operation"),
                  std::string::npos)
            << e.what();
    }
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

TEST(SlideRun, AnOperationAsObjectRuleIsRefusedByItsKind) {
    Fixture f;
    try {
        f.run(objectStageFile("none.geojson", R"({"name":"pixel.gaussian_blur","parameters":{}})"));
        ADD_FAILURE() << "an operation was accepted as an object rule";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("stage 'flag' uses the object rule 'pixel.gaussian_blur', which is an "
                                             "operation, not an object rule"),
                  std::string::npos)
            << e.what();
    }
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
}

// One file for two slides' workspaces, each with its own mask.
TEST(SlideRun, ImportPathOverridesTheFilesPath) {
    Fixture f;
    const std::string maskA = writeSquaresMask(f.dir.path() / "a.tif", {20});
    const std::string maskB = writeSquaresMask(f.dir.path() / "b.tif", {40, 100});
    const std::string missing = (f.dir.path() / "none.tif").u8string();
    const PipelineFile file = importFile("LabelMask", missing, "\"1\":\"tumour\"");
    const auto runWith = [&](const std::string& workspace, const std::string& mask) {
        SlideRun run(file, f.slide.c_str(), 0, workspace.c_str(), f.out.c_str(), Configuration::defaults());
        // The last call for a stage wins.
        return run.importPath("import", missing.c_str()).importPath("import", mask.c_str()).run();
    };
    const std::string other = (f.dir.path() / "ws2").u8string();
    EXPECT_EQ(runWith(f.workspace, maskA).stageObjectsImported(0), 1);
    EXPECT_EQ(runWith(other, maskB).stageObjectsImported(0), 2);
    EXPECT_EQ(leftsOf(f.workspace, "cells"), (std::vector<int64_t>{20}));
    EXPECT_EQ(leftsOf(other, "cells"), (std::vector<int64_t>{40, 100}));

    // The stored record is the file's with the path replaced: kind, policy and labels are kept.
    std::string expected = file.stageRecord(0);
    expected.replace(expected.find(jsonText(missing)), jsonText(missing).size(), jsonText(maskB));
    EXPECT_EQ(stageRecords(other)["import"], expected);

    // The same override again changes nothing; another path makes the stage run again.
    EXPECT_FALSE(ran(runWith(f.workspace, maskA), "import"));
    const SlideRunResult changed = runWith(f.workspace, maskB);
    EXPECT_TRUE(ran(changed, "import"));
    EXPECT_FALSE(ran(changed, "blobs"));
    EXPECT_EQ(leftsOf(f.workspace, "cells"), (std::vector<int64_t>{40, 100}));
}

TEST(SlideRun, ImportPathForANonImportStageIsRefusedBeforeDeclaring) {
    Fixture f;
    const std::string mask = writeSquaresMask(f.dir.path() / "a.tif", {20});
    const PipelineFile file = importFile("LabelMask", mask);
    const auto expectRefused = [&](const char* stage) {
        SlideRun run(file, f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
        run.importPath("import", mask.c_str()).importPath(stage, mask.c_str());
        try {
            run.run();
            ADD_FAILURE() << stage << ": no StageError";
        } catch (const StageError& e) {
            EXPECT_STREQ(e.stageName(), stage);
            EXPECT_NE(std::string(e.what()).find("'" + std::string(stage) + "'"), std::string::npos) << e.what();
        }
    };
    expectRefused("blobs");
    expectRefused("no-such-stage");
    EXPECT_FALSE(fs::exists(fs::u8path(f.workspace)));
    EXPECT_FALSE(fs::exists(fs::u8path(f.out)));

    // In a workspace that exists, the declarations stay as they were.
    f.run(file);
    const std::map<std::string, std::string> before = stageRecords(f.workspace);
    expectRefused("blobs");
    EXPECT_EQ(stageRecords(f.workspace), before);

    SlideRun run(file, f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(), Configuration::defaults());
    EXPECT_THROW(run.importPath(nullptr, "a.tif"), InvalidArgumentError);
    EXPECT_THROW(run.importPath("import", nullptr), InvalidArgumentError);
    EXPECT_THROW(run.importPath("import", ""), InvalidArgumentError);
}

// The runner refuses a file that cannot be opened before the stage starts, so its status stays.
TEST(SlideRun, MissingOverriddenFileFailsTheStage) {
    Fixture f;
    const std::string mask = writeSquaresMask(f.dir.path() / "a.tif", {20});
    const std::string missing = (f.dir.path() / "none.tif").u8string();
    SlideRun run(importFile("LabelMask", mask), f.slide.c_str(), 0, f.workspace.c_str(), f.out.c_str(),
                 Configuration::defaults());
    run.importPath("import", missing.c_str());
    try {
        run.run();
        ADD_FAILURE() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "import");
        EXPECT_NE(std::string(e.what()).find("import"), std::string::npos) << e.what();
        EXPECT_NE(std::string(e.what()).find(missing), std::string::npos) << e.what();
    }
    const WorkspacePtr ws = Workspace::openReadOnly(f.workspace.c_str(), Configuration::defaults());
    StageId id;
    ASSERT_TRUE(ws->stages().find("import", id));
    EXPECT_EQ(ws->stages().status(id), StageStatus::Pending);
    EXPECT_STREQ(ws->store()->stageStates().outcome(id), "");
    ws->close();
}
