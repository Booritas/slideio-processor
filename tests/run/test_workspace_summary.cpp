// Requirements: UR-API-8, UR-OBS-1, UR-EXE-10
#include "pipeline/test_support/synthetic_scene.hpp"
#include "workspace/support/test_slide.hpp"

#include <algorithm/detail/measurement_kinds.hpp>

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/core/provenance.hpp>
#include <slideio/processor/core/version.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/run/run.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/event_journal.hpp>
#include <slideio/processor/storage/geojson_import.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/scenesource.hpp>

#include <gtest/gtest.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace fs = std::filesystem;
namespace ts = slideio::processor::testing_support;

namespace {

using Names = std::vector<std::string>;

std::string summaryText(Workspace& workspace) {
    const int32_t length = describeWorkspace(workspace, nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    EXPECT_EQ(describeWorkspace(workspace, &text[0], length + 1), length);
    text.resize(static_cast<size_t>(length));
    return text;
}

rapidjson::Document parsed(const std::string& text) {
    rapidjson::Document doc;
    doc.Parse(text.c_str());
    EXPECT_FALSE(doc.HasParseError()) << text;
    return doc;
}

rapidjson::Document summaryOf(Workspace& workspace) { return parsed(summaryText(workspace)); }

std::string compact(const rapidjson::Value& value) {
    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    value.Accept(writer);
    return sb.GetString();
}

Names keysOf(const rapidjson::Value& object) {
    Names keys;
    for (const auto& member : object.GetObject()) keys.emplace_back(member.name.GetString());
    return keys;
}

Names stringsOf(const rapidjson::Value& array) {
    Names strings;
    for (const auto& item : array.GetArray()) strings.emplace_back(item.GetString());
    return strings;
}

// The element of an array of objects whose "name" is `name`.
const rapidjson::Value& named(const rapidjson::Value& array, const char* name) {
    static const rapidjson::Value none(rapidjson::kObjectType);
    for (const auto& item : array.GetArray()) {
        if (std::string(item["name"].GetString()) == name) return item;
    }
    ADD_FAILURE() << "no element named " << name;
    return none;
}

// Grey, dark pixels foreground, connected components: the nine discs of a blob slide.
// `measurements` is left out of the parameters when null.
PipelineSpec blobChain(const char* measurements = nullptr) {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    OperationParameters components;
    if (measurements != nullptr) components.setString("measurements", measurements);
    spec.operation("segment.connected_components", components);
    return spec;
}

PipelineSpec probChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.gaussian_blur", OperationParameters());
    return spec;
}

Names allKinds() {
    return Names(std::begin(detail::kMeasurementKindSpellings), std::end(detail::kMeasurementKindSpellings));
}

// A 600 x 600 blob slide of 0.5 um pixels in a writable workspace with the layers tissue and,
// over it, nuclei.
struct Fixture {
    Fixture() {
        fs::create_directories(dir.path());
        slide = ts::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 50800.0).u8string();
        path = (dir.path() / "ws").u8string();
        workspace = Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults());
        tissue = workspace->layerLifecycle().declareSemantic("tissue", workspace->layers().pixelLayer());
        nuclei = workspace->layerLifecycle().declareSemantic("nuclei", tissue);
    }
    ~Fixture() { workspace->close(); }

    StageStateWriter& states() { return workspace->store()->stageStateWriter(); }
    StageId declareBlobs(const char* name, LayerId layer, const char* measurements = nullptr) {
        StageDefinition def(name);
        def.writesLayer(layer).pipeline(blobChain(measurements));
        return workspace->stages().declare(def);
    }

    ts::TempDirectory dir;
    std::string slide;
    std::string path;
    WorkspacePtr workspace;
    LayerId tissue, nuclei;
};

// Describes the workspace through a second, read-only handle from inside a running stage's
// first progress report, and keeps the text, or what was thrown.
class DescribingObserver : public ProgressObserver {
public:
    explicit DescribingObserver(std::string path) : path_(std::move(path)) {}
    void onProgress(const char*, double, int64_t, int64_t) override {
        std::lock_guard<std::mutex> guard(mutex_);
        if (called_) return;
        called_ = true;
        try {
            const WorkspacePtr reader = Workspace::openReadOnly(path_.c_str(), Configuration::defaults());
            text_ = summaryText(*reader);
            reader->close();
        } catch (const std::exception& e) {
            error_ = e.what();
        }
    }
    std::string text() const { return text_; }
    std::string error() const { return error_; }

private:
    const std::string path_;
    std::mutex mutex_;
    bool called_ = false;
    std::string text_;
    std::string error_;
};

} // namespace

TEST(WorkspaceSummary, DescribesLayersStagesRastersAndVocabulary) {
    Fixture f;
    Workspace& ws = *f.workspace;
    Store& store = *ws.store();
    const RasterId prob =
        store.rasters().declare(RasterDeclaration("prob", DataType::Float32, 1).compression(RasterCompression::Lzw));

    // Complete: run. Its measurements are given out of catalog order.
    const StageId tissue = f.declareBlobs("tissue", f.tissue, "Shape,Area");
    StageRunner(ws, tissue).run();

    // Failed: it annotated a tissue object and imported an object with a new label first.
    Names reversed = allKinds();
    std::reverse(reversed.begin(), reversed.end());
    std::string selection;
    for (const std::string& kind : reversed) selection += (selection.empty() ? "" : ",") + kind;
    StageDefinition nucleiStage("nuclei");
    nucleiStage.readsLayer(f.tissue).writesLayer(f.nuclei).annotatesLayer(f.tissue).pipeline(
        blobChain(selection.c_str()));
    const StageId nuclei = ws.stages().declare(nucleiStage);
    {
        const CursorPtr cursor = store.objects().query(ObjectQuery().layer(f.tissue));
        ASSERT_TRUE(cursor->next());
        const ObjectId object = cursor->current().id();
        cursor->close();
        const AnnotationWriterPtr writer = store.annotations().writerForStage(nuclei);
        writer->assertMeasurement(object, "score", 0.5, MeasurementUnit::Dimensionless);
        writer->flush();
    }
    const fs::path geojson = f.dir.path() / "import.geojson";
    std::ofstream(geojson) << R"({"type":"FeatureCollection","features":[{"type":"Feature","geometry":)"
                              R"({"type":"Polygon","coordinates":[[[10,10],[20,10],[20,20],[10,20],[10,10]]]},)"
                              R"("properties":{"objectType":"annotation","classification":)"
                              R"({"name":"Imported oddity","color":[200,0,0]}}}]})";
    store.vocabulary().setImportPolicy(ImportPolicy::Permissive);
    ASSERT_EQ(GeoJsonImporter(store, f.nuclei, nuclei).import(geojson.u8string().c_str()).labelsRegistered(), 1);
    f.states().setStatus(nuclei, StageStatus::Failed, "tile (1, 2): \"bad\" pixels");
    f.states().setCounters(nuclei, "{}");

    // Pending: blocked by the failed stage, which it names.
    StageDefinition probStage("prob");
    probStage.writesRaster(prob).dependsOn("nuclei").pipeline(probChain());
    const StageId probId = ws.stages().declare(probStage);

    const rapidjson::Document doc = summaryOf(ws);
    EXPECT_EQ(keysOf(doc), (Names{"summaryVersion", "workspacePath", "isReadOnly", "slide", "pixelSize", "provenance",
                                  "layers", "rasters", "stages", "vocabulary", "measurementNames"}));
    EXPECT_EQ(doc["summaryVersion"].GetInt(), 1);
    EXPECT_STREQ(doc["workspacePath"].GetString(), ws.path());
    EXPECT_FALSE(doc["isReadOnly"].GetBool());

    const auto& slide = doc["slide"];
    EXPECT_EQ(keysOf(slide), (Names{"path", "sceneIndex", "sceneOpen", "width", "height", "channels", "levels"}));
    EXPECT_STREQ(slide["path"].GetString(), ws.slidePath());
    EXPECT_EQ(slide["sceneIndex"].GetInt(), 0);
    EXPECT_TRUE(slide["sceneOpen"].GetBool());
    EXPECT_EQ(slide["width"].GetInt64(), 600);
    EXPECT_EQ(slide["height"].GetInt64(), 600);
    EXPECT_EQ(slide["channels"].GetInt(), 3);
    EXPECT_EQ(slide["levels"].GetInt(), 1);

    EXPECT_EQ(keysOf(doc["pixelSize"]), (Names{"um", "overridden"}));
    EXPECT_NEAR(doc["pixelSize"]["um"].GetDouble(), 0.5, 1e-6);
    EXPECT_FALSE(doc["pixelSize"]["overridden"].GetBool());

    const Provenance provenance = store.provenance();
    EXPECT_EQ(keysOf(doc["provenance"]), (Names{"slideId", "libraryVersion", "created"}));
    EXPECT_STREQ(doc["provenance"]["slideId"].GetString(), provenance.slideId());
    EXPECT_STREQ(doc["provenance"]["libraryVersion"].GetString(), provenance.libraryVersion());
    EXPECT_EQ(doc["provenance"]["created"].GetInt64(), provenance.createdAtUnixMs());

    const auto& layers = doc["layers"];
    ASSERT_EQ(layers.Size(), 3u);
    for (const auto& layer : layers.GetArray()) {
        EXPECT_EQ(keysOf(layer), (Names{"name", "kind", "parent", "isDropped", "objectCount", "droppedObjectCount",
                                        "writerStages", "analysisLevel", "declaredMeasurementKinds",
                                        "assertedMeasurementNames"}));
        EXPECT_FALSE(layer["isDropped"].GetBool());
        EXPECT_EQ(layer["droppedObjectCount"].GetInt64(), 0);
    }
    const char* pixelName = ws.layers().name(ws.layers().pixelLayer());
    EXPECT_STREQ(layers[0]["name"].GetString(), pixelName);
    EXPECT_STREQ(layers[0]["kind"].GetString(), "Pixel");
    EXPECT_TRUE(layers[0]["parent"].IsNull());
    EXPECT_EQ(layers[0]["objectCount"].GetInt64(), 0);
    EXPECT_TRUE(layers[0]["writerStages"].Empty());
    EXPECT_TRUE(layers[0]["analysisLevel"].IsNull());
    EXPECT_TRUE(layers[0]["declaredMeasurementKinds"].Empty());
    EXPECT_TRUE(layers[0]["assertedMeasurementNames"].Empty());
    EXPECT_STREQ(layers[1]["name"].GetString(), "tissue");
    EXPECT_STREQ(layers[1]["kind"].GetString(), "Semantic");
    EXPECT_STREQ(layers[1]["parent"].GetString(), pixelName);
    EXPECT_EQ(layers[1]["objectCount"].GetInt64(), 9);
    EXPECT_EQ(stringsOf(layers[1]["writerStages"]), Names{"tissue"});
    ASSERT_TRUE(layers[1]["analysisLevel"].IsInt());
    EXPECT_EQ(layers[1]["analysisLevel"].GetInt(), 0);
    EXPECT_EQ(stringsOf(layers[1]["declaredMeasurementKinds"]), (Names{"Area", "Shape"}));
    EXPECT_EQ(stringsOf(layers[1]["assertedMeasurementNames"]), Names{"score"});
    EXPECT_STREQ(layers[2]["name"].GetString(), "nuclei");
    EXPECT_STREQ(layers[2]["parent"].GetString(), "tissue");
    EXPECT_EQ(layers[2]["objectCount"].GetInt64(), 0) << "the imported object belongs to a Failed stage";
    EXPECT_EQ(stringsOf(layers[2]["writerStages"]), Names{"nuclei"});
    EXPECT_EQ(stringsOf(layers[2]["declaredMeasurementKinds"]), allKinds());
    EXPECT_TRUE(layers[2]["assertedMeasurementNames"].Empty());

    ASSERT_EQ(doc["rasters"].Size(), 1u);
    const auto& raster = doc["rasters"][0];
    EXPECT_EQ(keysOf(raster), (Names{"name", "type", "planes", "compression", "isPopulated", "writerStage"}));
    EXPECT_STREQ(raster["name"].GetString(), "prob");
    EXPECT_STREQ(raster["type"].GetString(), dataTypeName(DataType::Float32));
    EXPECT_EQ(raster["planes"].GetInt(), 1);
    EXPECT_STREQ(raster["compression"].GetString(), "Lzw");
    EXPECT_FALSE(raster["isPopulated"].GetBool());
    EXPECT_TRUE(raster["writerStage"].IsNull());

    const auto& stages = doc["stages"];
    ASSERT_EQ(stages.Size(), 3u);
    for (rapidjson::SizeType i = 0; i < 3; ++i) {
        EXPECT_EQ(keysOf(stages[i]), (Names{"name", "status", "isStale", "staleSinceUnixMs", "dependencies",
                                            "isRunnable", "runBlocker", "outcome", "counters", "record"}));
        EXPECT_FALSE(stages[i]["isStale"].GetBool());
        EXPECT_EQ(stages[i]["staleSinceUnixMs"].GetInt64(), 0);
        const rapidjson::Document stored = parsed(ws.stages().configuration(ws.stages().at(static_cast<int32_t>(i))));
        EXPECT_TRUE(stages[i]["record"] == stored) << compact(stages[i]["record"]);
    }
    EXPECT_STREQ(stages[0]["name"].GetString(), "tissue");
    EXPECT_STREQ(stages[0]["status"].GetString(), "Complete");
    EXPECT_TRUE(stages[0]["dependencies"].Empty());
    EXPECT_TRUE(stages[0]["isRunnable"].GetBool());
    EXPECT_TRUE(stages[0]["runBlocker"].IsNull());
    EXPECT_STREQ(stages[0]["outcome"].GetString(), "");
    EXPECT_EQ(stages[0]["counters"]["objectsWritten"].GetInt64(), 9);
    EXPECT_STREQ(stages[1]["name"].GetString(), "nuclei");
    EXPECT_STREQ(stages[1]["status"].GetString(), "Failed");
    EXPECT_EQ(compact(stages[1]["dependencies"]), R"([{"stage":"tissue","explicit":false}])");
    EXPECT_TRUE(stages[1]["isRunnable"].GetBool());
    EXPECT_STREQ(stages[1]["outcome"].GetString(), "tile (1, 2): \"bad\" pixels");
    EXPECT_EQ(compact(stages[1]["counters"]), "{}");
    EXPECT_STREQ(stages[2]["name"].GetString(), "prob");
    EXPECT_STREQ(stages[2]["status"].GetString(), "Pending");
    EXPECT_EQ(compact(stages[2]["dependencies"]), R"([{"stage":"nuclei","explicit":true}])");
    EXPECT_FALSE(stages[2]["isRunnable"].GetBool());
    EXPECT_EQ(compact(stages[2]["runBlocker"]), R"({"reason":"DependencyIncomplete","stage":"nuclei"})");
    EXPECT_STREQ(stages[2]["outcome"].GetString(), "");
    EXPECT_TRUE(stages[2]["counters"].IsNull());

    const auto& vocabulary = doc["vocabulary"];
    ASSERT_EQ(static_cast<int32_t>(vocabulary.Size()), store.vocabulary().count());
    for (const auto& label : vocabulary.GetArray()) EXPECT_EQ(keysOf(label), (Names{"name", "origin"}));
    EXPECT_STREQ(vocabulary[0]["origin"].GetString(), "Standard");
    EXPECT_STREQ(named(vocabulary, "Imported oddity")["origin"].GetString(), "ImportRegistered");

    const Names names = stringsOf(doc["measurementNames"]);
    ASSERT_EQ(static_cast<int32_t>(names.size()), store.objects().measurementNameCount());
    for (const char* name : {"area", "area.um2", "compactness", "smoothness"}) {
        EXPECT_NE(std::find(names.begin(), names.end(), name), names.end()) << name;
    }

    // Once the raster's stage has run, the raster names it; a stale stage says since when.
    f.states().setStatus(nuclei, StageStatus::Complete);
    StageRunner(ws, probId).run();
    ws.stages().markStale(nuclei);
    const rapidjson::Document after = summaryOf(ws);
    EXPECT_TRUE(after["rasters"][0]["isPopulated"].GetBool());
    EXPECT_STREQ(after["rasters"][0]["writerStage"].GetString(), "prob");
    const auto& stale = named(after["stages"], "nuclei");
    EXPECT_TRUE(stale["isStale"].GetBool());
    EXPECT_GT(stale["staleSinceUnixMs"].GetInt64(), 0);
    EXPECT_EQ(stale["staleSinceUnixMs"].GetInt64(), store.stageStates().staleSinceUnixMs(nuclei));
    EXPECT_EQ(compact(named(after["stages"], "prob")["runBlocker"]),
              R"({"reason":"DependencyStale","stage":"nuclei"})");
}

TEST(WorkspaceSummary, CountsOnlyCompletedStagesObjects) {
    Fixture f;
    const LayerId seeds = f.workspace->layerLifecycle().declarePrimitive("seeds");
    const StageId tissue = f.declareBlobs("tissue", f.tissue);
    const StageId nuclei = f.declareBlobs("nuclei", f.nuclei);
    const StageId seedStage = f.declareBlobs("seeds", seeds);
    EXPECT_TRUE(named(summaryOf(*f.workspace)["layers"], "nuclei")["analysisLevel"].IsNull()) << "never written";
    for (const StageId stage : {tissue, nuclei, seedStage}) StageRunner(*f.workspace, stage).run();
    f.states().setStatus(nuclei, StageStatus::Running);
    ASSERT_EQ(f.workspace->store()->objects().objectCountInLayer(f.nuclei), 9);
    f.workspace->layers().dropPrimitive(seeds);

    const rapidjson::Document doc = summaryOf(*f.workspace);
    EXPECT_EQ(named(doc["layers"], "tissue")["objectCount"].GetInt64(), 9);
    EXPECT_EQ(named(doc["layers"], "nuclei")["objectCount"].GetInt64(), 0);
    const auto& dropped = named(doc["layers"], "seeds");
    EXPECT_STREQ(dropped["kind"].GetString(), "Primitive");
    EXPECT_TRUE(dropped["parent"].IsNull());
    EXPECT_TRUE(dropped["isDropped"].GetBool());
    EXPECT_EQ(dropped["objectCount"].GetInt64(), 0);
    EXPECT_EQ(dropped["droppedObjectCount"].GetInt64(), 9);
}

TEST(WorkspaceSummary, DeclaredKindsAreTheUnionOfTheWritersWithDefaultsApplied) {
    Fixture f;
    f.declareBlobs("first", f.tissue, "PlaneMean,Area");
    f.declareBlobs("second", f.tissue, "Shape,Area");
    f.declareBlobs("none", f.nuclei, "");
    const rapidjson::Document doc = summaryOf(*f.workspace);
    EXPECT_EQ(stringsOf(named(doc["layers"], "tissue")["writerStages"]), (Names{"first", "second"}));
    EXPECT_EQ(stringsOf(named(doc["layers"], "tissue")["declaredMeasurementKinds"]),
              (Names{"Area", "Shape", "PlaneMean"}));
    EXPECT_TRUE(named(doc["layers"], "nuclei")["declaredMeasurementKinds"].Empty());

    // A stage that leaves the parameter out records the operation's default selection.
    Names standard;
    for (int32_t kind = 0; kind < detail::kMeasurementKindCount; ++kind) {
        if (MeasurementSelection::standard().contains(static_cast<MeasurementKind>(kind))) {
            standard.emplace_back(detail::kMeasurementKindSpellings[kind]);
        }
    }
    f.declareBlobs("default", f.nuclei);
    EXPECT_EQ(stringsOf(named(summaryOf(*f.workspace)["layers"], "nuclei")["declaredMeasurementKinds"]), standard);
}

// A layer filled from a GeoJSON file and one filled from a label mask: what a tool that has
// only the summary and the event journal learns about them.
TEST(WorkspaceSummary, DescribesImportStages) {
    Fixture f;
    Workspace& ws = *f.workspace;
    const std::string geojson = (f.dir.path() / "regions.geojson").u8string();
    std::ofstream(fs::u8path(geojson)) << R"({"type":"FeatureCollection","features":[{"type":"Feature","geometry":)"
                                          R"({"type":"Polygon","coordinates":[[[10,10],[20,10],[20,20],[10,20],)"
                                          R"([10,10]]]},"properties":{"measurements":{"score":12.5}}}]})";
    const std::string mask = (f.dir.path() / "nuclei.tif").u8string();
    ts::writeTestMask(fs::u8path(mask), 600, 600, DataType::UInt16, [](int64_t x, int64_t y) -> int64_t {
        if (y < 100 || y >= 120) return 0;
        return x < 30 ? 1 : (x >= 300 && x < 340 ? 2 : 0);
    });
    StageDefinition regions("regions");
    regions.writesLayer(f.tissue).importsFile(ImportKind::GeoJson, geojson.c_str());
    StageDefinition nuclei("nuclei");
    nuclei.writesLayer(f.nuclei).importsFile(ImportKind::LabelMask, mask.c_str()).labelValue(1, "tumour");
    const StageId regionsId = ws.stages().declare(regions);
    const StageId nucleiId = ws.stages().declare(nuclei);
    EventJournal& journal = ws.store()->events();
    const int64_t before = journal.newestSequence();
    StageRunner(ws, regionsId).run();
    StageRunner(ws, nucleiId).run();

    const rapidjson::Document doc = summaryOf(ws);
    const auto expectStage = [&](const char* name, StageId id, const char* kind, const std::string& path,
                                 const char* labels, int64_t imported) {
        SCOPED_TRACE(name);
        const auto& stage = named(doc["stages"], name);
        EXPECT_STREQ(stage["status"].GetString(), "Complete");
        EXPECT_TRUE(stage["dependencies"].Empty());
        EXPECT_EQ(stage["counters"]["objectsImported"].GetInt64(), imported);
        const auto& record = stage["record"];
        ASSERT_TRUE(record.IsObject());
        EXPECT_TRUE(record == parsed(ws.stages().configuration(id))) << compact(record);
        EXPECT_EQ(record["stageRecordVersion"].GetInt(), 2);
        EXPECT_TRUE(record["pipeline"].IsNull());
        ASSERT_TRUE(record.HasMember("import"));
        EXPECT_STREQ(record["import"]["kind"].GetString(), kind);
        EXPECT_EQ(record["import"]["path"].GetString(), path);
        EXPECT_STREQ(record["import"]["policy"].GetString(), "Strict");
        EXPECT_EQ(compact(record["import"]["labelValues"]), labels);
    };
    expectStage("regions", regionsId, "GeoJson", geojson, "{}", 1);
    expectStage("nuclei", nucleiId, "LabelMask", mask, R"({"1":"tumour"})", 2);

    const auto& tissueLayer = named(doc["layers"], "tissue");
    EXPECT_EQ(stringsOf(tissueLayer["writerStages"]), Names{"regions"});
    EXPECT_EQ(tissueLayer["objectCount"].GetInt64(), 1);
    const auto& nucleiLayer = named(doc["layers"], "nuclei");
    EXPECT_EQ(stringsOf(nucleiLayer["writerStages"]), Names{"nuclei"});
    EXPECT_EQ(nucleiLayer["objectCount"].GetInt64(), 2);
    ASSERT_TRUE(nucleiLayer["analysisLevel"].IsInt());
    EXPECT_EQ(nucleiLayer["analysisLevel"].GetInt(), 0);
    // An import computes no measurement kind and asserts no name: the names its objects carry
    // are in the workspace's list, the mask's value beside the geometry of the traced regions.
    for (const auto* layer : {&tissueLayer, &nucleiLayer}) {
        EXPECT_TRUE((*layer)["declaredMeasurementKinds"].Empty());
        EXPECT_TRUE((*layer)["assertedMeasurementNames"].Empty());
    }
    EXPECT_EQ(stringsOf(doc["measurementNames"]), (Names{"area", "area.um2", "maskValue", "perimeter", "perimeter.um", "score"}));

    // A reader at the position before the runs sees each stage add its objects and complete.
    std::map<int32_t, int64_t> added;
    std::map<int32_t, StageStatus> last;
    const EventCursorPtr changes = journal.subscribe(before);
    while (changes->next(0)) {
        const Event& event = changes->current();
        if (event.kind() == EventKind::ObjectsAdded) added[event.stage().value()] += event.objectCount();
        if (event.kind() == EventKind::StageStateChanged) last[event.stage().value()] = event.stageStatus();
    }
    EXPECT_EQ(added, (std::map<int32_t, int64_t>{{regionsId.value(), 1}, {nucleiId.value(), 2}}));
    EXPECT_EQ(last, (std::map<int32_t, StageStatus>{{regionsId.value(), StageStatus::Complete},
                                                    {nucleiId.value(), StageStatus::Complete}}));
}

TEST(WorkspaceSummary, ARedeclaredStageIsAWriterOfItsCurrentLayersOnly) {
    Fixture f;
    f.declareBlobs("moved", f.tissue, "Shape");
    const StageId moved = f.declareBlobs("moved", f.nuclei, "Area");
    StageRunner(*f.workspace, moved).run();
    ASSERT_EQ(f.workspace->layers().writerStageCount(f.tissue), 1) << "the store keeps the dropped writer";

    const rapidjson::Document doc = summaryOf(*f.workspace);
    const auto& before = named(doc["layers"], "tissue");
    EXPECT_TRUE(before["writerStages"].Empty());
    EXPECT_TRUE(before["declaredMeasurementKinds"].Empty());
    EXPECT_TRUE(before["analysisLevel"].IsNull());
    const auto& now = named(doc["layers"], "nuclei");
    EXPECT_EQ(stringsOf(now["writerStages"]), Names{"moved"});
    EXPECT_EQ(stringsOf(now["declaredMeasurementKinds"]), Names{"Area"});
    ASSERT_TRUE(now["analysisLevel"].IsInt());
    EXPECT_EQ(now["analysisLevel"].GetInt(), 0);
    EXPECT_EQ(now["objectCount"].GetInt64(), 9);
}

TEST(WorkspaceSummary, ReadOnlyObserverDescribesWhileAWriterRuns) {
    Fixture f;
    const StageId tissue = f.declareBlobs("tissue", f.tissue);
    DescribingObserver observer(f.path);
    StageRunner runner(*f.workspace, tissue);
    runner.progress(&observer);
    runner.run();
    EXPECT_EQ(observer.error(), "");
    ASSERT_FALSE(observer.text().empty());
    const rapidjson::Document doc = parsed(observer.text());
    EXPECT_TRUE(doc["isReadOnly"].GetBool());
    EXPECT_TRUE(doc["slide"]["sceneOpen"].GetBool());
    const auto& stage = named(doc["stages"], "tissue");
    EXPECT_STREQ(stage["status"].GetString(), "Running");
    EXPECT_TRUE(stage["counters"].IsNull());
    EXPECT_EQ(named(doc["layers"], "tissue")["objectCount"].GetInt64(), 0);
}

TEST(WorkspaceSummary, DescribesAStoreWhoseSlideIsMissing) {
    ts::TempDirectory dir;
    fs::create_directories(dir.path());
    const fs::path slide = ts::writeTestSlide(dir.path() / "slide.tif", 64, 48);
    // A scene that names the file without holding it open, so it can be removed on Windows too.
    const auto source = std::make_shared<ts::SyntheticSource>(
        std::vector<ts::SyntheticLevel>{{64, 48, 0, 0}},
        std::vector<slideio::DataType>{slideio::DataType::DT_Byte}, [](int, int64_t, int64_t) { return 0.0; });
    slideio::SceneMetadata metadata = source->metadata();
    metadata.reportedFilePath = slide.u8string();
    const WorkspacePtr ws =
        Workspace::create((dir.path() / "ws").u8string().c_str(), slideio::makeScene(source, metadata),
                          slide.u8string().c_str(), 0, Configuration::defaults());
    ws->layerLifecycle().declareSemantic("tissue", ws->layers().pixelLayer());
    {
        const rapidjson::Document present = summaryOf(*ws);
        ASSERT_TRUE(present["slide"]["sceneOpen"].GetBool());
        EXPECT_EQ(present["slide"]["height"].GetInt64(), 48);
    }

    ASSERT_TRUE(fs::remove(slide));
    const rapidjson::Document doc = summaryOf(*ws);
    EXPECT_EQ(keysOf(doc["slide"]), (Names{"path", "sceneIndex", "sceneOpen"}));
    EXPECT_FALSE(doc["slide"]["sceneOpen"].GetBool());
    EXPECT_STREQ(doc["slide"]["path"].GetString(), ws->slidePath());
    EXPECT_STREQ(doc["provenance"]["slideId"].GetString(), ws->slidePath());
    EXPECT_STREQ(named(doc["layers"], "tissue")["kind"].GetString(), "Semantic");
    EXPECT_FALSE(doc["vocabulary"].Empty());
    ws->close();
}

TEST(WorkspaceSummary, StatusSpellingsIncludeCancelled) {
    Fixture f;
    const StageId tissue = f.declareBlobs("tissue", f.tissue);
    StageDefinition dependent("nuclei");
    dependent.readsLayer(f.tissue).writesLayer(f.nuclei).pipeline(blobChain());
    f.workspace->stages().declare(dependent);
    const std::vector<std::pair<StageStatus, std::string>> spellings = {{StageStatus::Pending, "Pending"},
                                                                        {StageStatus::Running, "Running"},
                                                                        {StageStatus::Complete, "Complete"},
                                                                        {StageStatus::Failed, "Failed"},
                                                                        {StageStatus::Cancelled, "Cancelled"}};
    for (const auto& [status, spelling] : spellings) {
        f.states().setStatus(tissue, status);
        EXPECT_EQ(named(summaryOf(*f.workspace)["stages"], "tissue")["status"].GetString(), spelling);
    }
    f.states().setStatus(tissue, StageStatus::Cancelled, "cancelled");
    const rapidjson::Document doc = summaryOf(*f.workspace);
    EXPECT_STREQ(named(doc["stages"], "tissue")["outcome"].GetString(), "cancelled");
    EXPECT_EQ(compact(named(doc["stages"], "nuclei")["runBlocker"]),
              R"({"reason":"DependencyIncomplete","stage":"tissue"})");
}

TEST(WorkspaceSummary, UnparsableStoredTextBecomesAString) {
    Fixture f;
    const StageId tissue = f.declareBlobs("tissue", f.tissue);
    f.states().setConfiguration(tissue, "{not \"json\"");
    f.workspace->close();
    const WorkspacePtr reader = Workspace::openReadOnly(f.path.c_str(), Configuration::defaults());
    const rapidjson::Document doc = summaryOf(*reader);
    const auto& stage = named(doc["stages"], "tissue");
    ASSERT_TRUE(stage["record"].IsString());
    EXPECT_STREQ(stage["record"].GetString(), "{not \"json\"");
    EXPECT_FALSE(stage["isRunnable"].GetBool());
    EXPECT_EQ(compact(stage["runBlocker"]), R"({"reason":"Unreadable","stage":null})");
    EXPECT_EQ(stringsOf(named(doc["layers"], "tissue")["writerStages"]), Names{"tissue"})
        << "an unreadable stage's stored layers stand";
    reader->close();
}

TEST(WorkspaceSummary, FillCallerBufferConvention) {
    Fixture f;
    const std::string full = summaryText(*f.workspace);
    const int32_t length = static_cast<int32_t>(full.size());
    EXPECT_EQ(std::strlen(full.c_str()), full.size());

    char small[8];
    std::memset(small, 'x', sizeof(small));
    EXPECT_EQ(describeWorkspace(*f.workspace, small, 5), length);
    EXPECT_EQ(std::string(small), full.substr(0, 4));
    EXPECT_EQ(small[5], 'x') << "nothing is written past the capacity";

    std::memset(small, 'x', sizeof(small));
    EXPECT_EQ(describeWorkspace(*f.workspace, small, 0), length);
    EXPECT_EQ(describeWorkspace(*f.workspace, small, -1), length);
    EXPECT_EQ(small[0], 'x');
    EXPECT_EQ(describeWorkspace(*f.workspace, nullptr, 100), length);
}
