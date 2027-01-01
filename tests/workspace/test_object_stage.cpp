// Requirements: UR-STG-14, UR-EXE-10, UR-CLS-1, UR-RES-5
// An object stage run by StageRunner: a catalogued rule visits the selected objects of a layer
// and annotates them, under the transitions, counters and failure handling of a tile stage.
// The ObjectStage tests use rules of the tests' own, the ThresholdClasses tests the built-in one.
#include "common/raw_sqlite.hpp"
#include "common/temp_path.hpp"
#include "pipeline/test_support/test_rules.hpp"
#include "storage/raster_test_util.hpp"
#include "workspace/support/score_rule.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/event_journal.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kLabel = "test-positive";  // not in the standard vocabulary

// Nine 10 x 10 squares scored 0.1 to 0.9 from left to right; the one at index `unscored` has no score.
std::string scoredSquares(int unscored = -1) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (int i = 0; i < 9; ++i) {
        const std::string x0 = std::to_string(10 + 50 * i), x1 = std::to_string(20 + 50 * i);
        out += (i == 0 ? "" : ",") + std::string(R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[)") +
               x0 + ",10],[" + x1 + ",10],[" + x1 + ",20],[" + x0 + ",20],[" + x0 +
               R"(,10]]]},"properties":{)" +
               (i == unscored ? "" : R"("measurements.score":0.)" + std::to_string(i + 1)) + "}}";
    }
    return out + "]}";
}

// Two regions that hold every scored square between them: the left edges are 0 and 235.
constexpr const char* kRegions =
    R"({"type":"FeatureCollection","features":[)"
    R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[0,0],[235,0],[235,100],[0,100],[0,0]]]},)"
    R"("properties":{}},)"
    R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[235,0],[500,0],[500,100],[235,100],[235,0]]]},)"
    R"("properties":{}}]})";

OperationParameters flagParameters(double threshold) {
    return OperationParameters().setString("label", kLabel).setDouble("threshold", threshold);
}

constexpr const char* kProbe = "object.test.probe";

// What the running test has the probing rule do, called with the runner's own context and
// declaration view on the test's thread. Reset when the test's Probe goes out of scope.
struct Probe {
    Probe() { current = this; }
    ~Probe() { current = nullptr; }
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;

    std::function<void(const RuleContext&, const StageDeclarationView&)> validate;
    std::function<void(RuleContext&)> prepare;
    std::function<bool(const ObjectView&, AnnotationSink&)> apply;  // without one, objects are skipped

    static Probe* current;
};
Probe* Probe::current = nullptr;

// Runs the test's Probe, after refusing a `layer` the stage does not read.
class ProbeRule : public ObjectRule {
public:
    explicit ProbeRule(std::string layer) : layer_(std::move(layer)) {}
    const char* name() const noexcept override { return kProbe; }
    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        if (!layer_.empty() && !stage.readsLayerNamed(layer_.c_str())) {
            throw InvalidArgumentError(("parameter 'layer' names layer \"" + layer_ +
                                        "\", which the stage does not declare with readsLayer")
                                           .c_str());
        }
        if (Probe::current != nullptr && Probe::current->validate) Probe::current->validate(context, stage);
    }
    void prepare(RuleContext& context, const ObjectQuery&) override {
        if (Probe::current != nullptr && Probe::current->prepare) Probe::current->prepare(context);
    }
    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        return Probe::current != nullptr && Probe::current->apply && Probe::current->apply(object, sink);
    }

private:
    std::string layer_;
};

class ProbeRuleFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kProbe; }
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        return std::make_unique<ProbeRule>(parameters.getString("layer", ""));
    }
    const char* description() const override { return "Runs what the test asks."; }
    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        visit(layer_, context);
    }
    const char* correctnessReference() const override { return "Analytic"; }

private:
    ParameterDescriptor layer_ = ParameterDescriptor::text("layer");
};

std::string jsonOf(const OperationParameters& parameters) {
    const int32_t length = parameters.toJson(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    parameters.toJson(text.data(), length + 1);
    text.pop_back();
    return text;
}

// A workspace whose layer `cells` the stage `import` has filled with the scored squares.
struct Fixture {
    explicit Fixture(const Configuration& configuration = Configuration::defaults(),
                     const std::string& squares = scoredSquares(), double dotsPerInch = 0,
                     bool withRegions = false)
        : config(configuration) {
        rule = testing_support::registerScoreFlagRule();
        testing_support::registerRuleOnce(std::make_shared<ProbeRuleFactory>());
        fs::create_directories(dir.path());
        const fs::path slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, dotsPerInch);
        workspace =
            Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
        LayerId above = workspace->layers().pixelLayer();
        if (withRegions) {
            regions = workspace->layerLifecycle().declareSemantic("regions", above);
            above = regions;
            import("import-regions", regions, "regions.geojson", kRegions);
        }
        cells = workspace->layerLifecycle().declareSemantic("cells", above);
        producer = import("import", cells, "cells.geojson", squares);
    }
    ~Fixture() { workspace->close(); }

    // Declares and runs a stage that fills a layer from GeoJSON text.
    StageId import(const char* stage, LayerId layer, const char* file, const std::string& text) {
        const std::string geojson = (dir.path() / file).u8string();
        writeFile(fs::u8path(geojson), text);
        StageDefinition def(stage);
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, geojson.c_str());
        const StageId id = workspace->stages().declare(def);
        StageRunner(*workspace, id).run();
        return id;
    }

    // The stage `flag`: the rule over `selection`, the whole layer without one.
    StageDefinition flag(const OperationParameters& parameters) { return flag(parameters, ObjectQuery().layer(cells)); }
    StageDefinition flag(const OperationParameters& parameters, const ObjectQuery& selection) {
        StageDefinition def("flag");
        def.selectsObjects(selection).objectRule(rule, parameters);
        return def;
    }
    StageId declareFlag(double threshold) { return workspace->stages().declare(flag(flagParameters(threshold))); }

    // The stage `probe`: the probing rule over the whole layer.
    StageDefinition probe(const OperationParameters& parameters = OperationParameters(),
                          const char* stage = "probe") {
        StageDefinition def(stage);
        def.selectsObjects(ObjectQuery().layer(cells)).objectRule(kProbe, parameters);
        return def;
    }

    StageStatus status(StageId stage) { return workspace->stages().status(stage); }
    const StageStateReader& states() { return workspace->store()->stageStates(); }
    VocabularyRegistry& vocabulary() { return workspace->store()->vocabulary(); }
    const EdgeStore& edges() { return workspace->store()->edges(); }
    int64_t objectCount() { return workspace->store()->objects().count(ObjectQuery().layer(cells)); }

    // The left edges of the objects the stage labelled, ascending.
    std::vector<int64_t> flagged(StageId stage) {
        std::vector<int64_t> out;
        const StorePtr store = workspace->store();
        const CursorPtr cursor = store->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) {
            const ObjectId id = cursor->current().id();
            for (int32_t i = 0; i < store->annotations().labelCount(id); ++i) {
                if (store->annotations().labelAssertedBy(id, i) != stage) continue;
                EXPECT_STREQ(store->vocabulary().name(store->annotations().labelAt(id, i)), kLabel);
                out.push_back(cursor->current().boundingBox().x);
            }
        }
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

    const char* rule = nullptr;
    TempDirectory dir;
    Configuration config;
    WorkspacePtr workspace;
    LayerId regions;   // above `cells`, holding kRegions; invalid unless asked for
    LayerId cells;
    StageId producer;  // `import`
};

// A fixture whose `cells` lie beneath the layer `regions`.
struct RegionFixture : Fixture {
    explicit RegionFixture(const Configuration& configuration = Configuration::defaults())
        : Fixture(configuration, scoredSquares(), 0, true) {}

    // The stage `stage`: the probing rule over the cells, reading the regions.
    StageDefinition relating(const char* stage = "probe") {
        StageDefinition def = probe(OperationParameters(), stage);
        def.readsLayer(regions);
        return def;
    }

    // The ids of a layer's objects, ascending.
    std::vector<ObjectId> idsOf(LayerId layer) {
        std::vector<ObjectId> out;
        const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(layer));
        while (cursor->next()) out.push_back(cursor->current().id());
        return out;
    }

    // Expects every cell attached to `region`, by one edge each.
    void expectEveryCellIn(ObjectId region) {
        const std::vector<ObjectId> ids = idsOf(cells);
        EXPECT_EQ(ids.size(), 9u);
        for (const ObjectId cell : ids) {
            ObjectId parent;
            EXPECT_TRUE(edges().parentOf(cell, parent));
            EXPECT_EQ(parent, region);
        }
        EXPECT_EQ(edges().parentEdgeCount(), 9);
    }
};

// A fixture with a declared Float64 raster `r` and an Int32 raster `i32`, and the rule that
// writes a 2 x 2 tile of `value` into a raster.
struct RasterFixture : Fixture {
    RasterFixture() {
        writingRule = testing_support::registerRasterTestRule();
        r = rasters().declare(RasterDeclaration("r", DataType::Float64, 1));
        i32 = rasters().declare(RasterDeclaration("i32", DataType::Int32, 1));
    }

    RasterRegistry& rasters() { return workspace->store()->rasters(); }

    // Declares the stage `s`: `rule` over the cells, writing `raster`.
    StageId declare(const char* name, const OperationParameters& parameters, RasterId raster) {
        StageDefinition def("s");
        def.selectsObjects(ObjectQuery().layer(cells)).objectRule(name, parameters).writesRaster(raster);
        return workspace->stages().declare(def);
    }

    // The sample of `r` at (0, 0), as its source reads it.
    double sampleOfR() {
        const auto view = makeView(0, Rect64{0, 0, 2, 2}, 2, 2, DataType::Float64, 1, -1.0);
        rasters().sourceFor(r)->fillTile(view->view);
        return *static_cast<const double*>(view->view.planeData(0));
    }

    const char* writingRule = nullptr;
    RasterId r;
    RasterId i32;
};

Configuration batchesOf(int64_t size) {
    return ConfigurationBuilder(Configuration::defaults()).objectBatchSize(size).build();
}

// Runs the runner, expecting a StageError of the stage whose text holds `text`.
void expectRefused(StageRunner& runner, const std::string& text, const char* stage = "flag") {
    try {
        runner.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), stage);
        EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
    }
}

constexpr const char* kThresholdClasses = "object.threshold_classes";

OperationParameters classParameters(const std::vector<double>& cutoffs, const std::vector<const char*>& classes,
                                    const char* measurement = "score") {
    return OperationParameters()
        .setString("measurement", measurement)
        .setDoubleArray("cutoffs", cutoffs.data(), static_cast<int32_t>(cutoffs.size()))
        .setStringArray("classes", classes.data(), static_cast<int32_t>(classes.size()));
}

// Three bins of three squares each.
OperationParameters threeClasses() { return classParameters({0.35, 0.65}, {"low", "mid", "high"}); }

// A stage `name` that runs object.threshold_classes over the whole layer.
StageDefinition classStage(const Fixture& f, const char* name, const OperationParameters& parameters) {
    StageDefinition def(name);
    def.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(kThresholdClasses, parameters);
    return def;
}

// What a stage asserted, by the left edge of the object: "<label>:<class>", nothing for a skipped one.
std::map<int64_t, std::string> classesOf(Fixture& f, StageId stage) {
    std::map<int64_t, std::string> out;
    const StorePtr store = f.workspace->store();
    const AnnotationStore& notes = store->annotations();
    const CursorPtr cursor = store->objects().query(ObjectQuery().layer(f.cells));
    while (cursor->next()) {
        const ObjectId id = cursor->current().id();
        std::string text;
        for (int32_t i = 0; i < notes.labelCount(id); ++i) {
            if (notes.labelAssertedBy(id, i) == stage) text += store->vocabulary().name(notes.labelAt(id, i));
        }
        Measurement value;
        if (notes.assertedMeasurement(id, "class", stage, value)) {
            EXPECT_EQ(value.unit(), MeasurementUnit::Dimensionless);
            text += ":" + std::to_string(static_cast<int>(value.value()));
        }
        if (!text.empty()) out[cursor->current().boundingBox().x] = text;
    }
    return out;
}

using Classes = std::map<int64_t, std::string>;

using Report = std::tuple<std::string, double, int64_t, int64_t>;

class RecordReports : public ProgressObserver {
public:
    void onProgress(const char* stageName, double fraction, int64_t completed, int64_t total) override {
        reports.emplace_back(stageName, fraction, completed, total);
    }
    std::vector<Report> reports;
};

class CancelOnFirst : public ProgressObserver {
public:
    explicit CancelOnFirst(CancellationSource& source) : source_(source) {}
    void onProgress(const char*, double, int64_t completed, int64_t) override {
        last = completed;
        source_.cancel();
    }
    int64_t last = 0;

private:
    CancellationSource& source_;
};

}  // namespace

TEST(ObjectStage, RunsTheRuleOverTheSelectionAndCounts) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner runner(*f.workspace, id);
    runner.run();

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_FALSE(f.workspace->stages().isStale(id));
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{210, 260, 310, 360, 410}));
    EXPECT_EQ(runner.objectsAnnotated(), 5);
    EXPECT_EQ(runner.objectsSkipped(), 4);
    EXPECT_EQ(runner.labelsRegistered(), 1);
    EXPECT_EQ(runner.objectsWritten(), 0);
    EXPECT_STREQ(f.states().outcome(id), "");
    EXPECT_STREQ(f.states().counters(id),
                 R"({"objectsWritten":0,"edgesAsserted":0,"derivedEdges":0,"truncatedObjects":0,"droppedPixels":0,)"
                 R"("removedObjects":0,"keptWholeObjects":0,"oversizeObjects":0,"mergedObjects":0,)"
                 R"("objectsImported":0,)"
                 R"("labelsRegistered":1,"featuresSkipped":0,"objectsAnnotated":5,"objectsSkipped":4})");
}

TEST(ObjectStage, VisitsOnlyTheSelectedObjects) {
    Fixture f;
    const StageId id = f.workspace->stages().declare(
        f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).measurementAtMost("score", 0.65)));
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{210, 260}));
    EXPECT_EQ(runner.objectsAnnotated(), 2);
    EXPECT_EQ(runner.objectsSkipped(), 4);
}

TEST(ObjectStage, RerunDiscardsTheEarlierAnnotationsAndKeepsTheObjects) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.flagged(id).size(), 5u);

    ASSERT_EQ(f.declareFlag(0.85), id);
    EXPECT_TRUE(f.workspace->stages().isStale(id));
    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_TRUE(again.isRerun());
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{410}));
    EXPECT_EQ(again.objectsAnnotated(), 1);
    EXPECT_EQ(again.objectsSkipped(), 8);
    EXPECT_EQ(again.labelsRegistered(), 0) << "the first run registered the label";
    EXPECT_EQ(f.objectCount(), 9);
}

TEST(ObjectStage, GoesStaleWhenTheLayersProducerReruns) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    const StageRegistry& stages = f.workspace->stages();
    ASSERT_EQ(stages.dependencyCount(id), 1);  // through the selection's layer alone
    EXPECT_EQ(stages.dependencyAt(id, 0), f.producer);
    EXPECT_FALSE(stages.isExplicitDependency(id, 0));
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));

    StageRunner(*f.workspace, f.producer).run();
    EXPECT_TRUE(stages.isStale(id));
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    EXPECT_EQ(f.flagged(id).size(), 5u);
}

TEST(ObjectStage, ACancelledTokenBeforeTheRunChangesNothing) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    const int32_t labels = f.vocabulary().count();
    CancellationSource source;
    source.cancel();
    StageRunner runner(*f.workspace, id);
    runner.cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "flag");
    }
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_FALSE(f.journalHolds(EventKind::ObjectsAnnotated));
    EXPECT_EQ(f.vocabulary().count(), labels);
}

TEST(ObjectStage, CancellationDuringThePassLeavesCancelled) {
    Fixture f(batchesOf(2));
    // Every object is labelled, so the first report, after two objects, follows a committed batch.
    const StageId id = f.declareFlag(0.0);
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "flag");
        EXPECT_NE(std::string(e.what()).find("stage \"flag\" was cancelled"), std::string::npos) << e.what();
    }
    EXPECT_EQ(observer.last, 2) << "the pass went on after the cancellation";
    EXPECT_TRUE(f.journalHolds(EventKind::ObjectsAnnotated)) << "no batch was committed before the cancellation";
    EXPECT_EQ(f.workspace->store()->annotations().labelAnnotationCount(), 0);
    EXPECT_EQ(f.status(id), StageStatus::Cancelled);
    EXPECT_STREQ(f.states().outcome(id), "cancelled");
    EXPECT_STREQ(f.states().counters(id), "{}");
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 0);
    EXPECT_EQ(f.objectCount(), 9);
}

TEST(ObjectStage, ARuleNamingAnUndeclaredStageIsRefusedAtTheGate) {
    Fixture f;
    const int32_t labels = f.vocabulary().count();
    const StageId id = f.workspace->stages().declare(f.flag(flagParameters(0.45).setString("source", "x")));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused,
                  "stage \"flag\" cannot run: parameter 'source' names stage \"x\", which the stage does not "
                  "declare with dependsOn");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_EQ(f.vocabulary().count(), labels);

    // Declared, it runs; `import` asserted no score, it produced one, so every object is skipped.
    StageDefinition declared = f.flag(flagParameters(0.45).setString("source", "import"));
    declared.dependsOn("import");
    ASSERT_EQ(f.workspace->stages().declare(declared), id);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 9);
}

TEST(ObjectStage, ARefusedRerunKeepsTheEarlierAnnotations) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner(*f.workspace, id).run();
    f.workspace->stages().declare(f.flag(flagParameters(0.45).setString("source", "x")));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused, "parameter 'source'");
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.flagged(id).size(), 5u);
}

TEST(ObjectStage, ARuleTheCatalogCannotCreateIsRefusedAtTheGate) {
    Fixture f;
    const auto refusalOf = [&f](const char* rule, const OperationParameters& parameters, const std::string& text) {
        StageDefinition def("flag");
        def.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(rule, parameters);
        const StageId id = f.workspace->stages().declare(def);
        StageRunner runner(*f.workspace, id);
        expectRefused(runner, text);
        EXPECT_EQ(f.status(id), StageStatus::Pending);
    };
    refusalOf("object.test.unknown", OperationParameters(), "no object rule named 'object.test.unknown' is registered");
    refusalOf("pixel.gaussian_blur", OperationParameters(), "'pixel.gaussian_blur' is an operation, not an object rule");
    refusalOf(f.rule, OperationParameters(), "the parameter 'label' is missing");  // a required parameter is missing
}

TEST(ObjectStage, UnknownLabelInSelectionIsRefusedAtTheGate) {
    Fixture f;
    const auto declare = [&f] {
        return f.workspace->stages().declare(
            f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).label(LabelId(999))));
    };
    // A label the store does not hold is refused by the declaration: the record names it.
    EXPECT_THROW(declare(), InvalidArgumentError);

    // One a newer library's vocabulary put in the store is declared, and refused at the gate.
    const std::string path = (f.dir.path() / "ws").u8string();
    f.workspace->close();
    rawExec(fs::u8path(path) / "workspace.store", "INSERT INTO labels(id, name, origin) VALUES (999, 'newer', 0)");
    f.workspace = Workspace::open(path.c_str(), f.config);
    const StageId id = declare();
    StageRunner runner(*f.workspace, id);
    expectRefused(runner, "stage \"flag\" cannot run: its selection filters on label 999, which this library's "
                          "vocabulary does not know");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
}

TEST(ObjectStage, ARuleNamingAnUndeclaredLayerIsRefusedAtTheGate) {
    Fixture f;
    const LayerId x = f.workspace->layerLifecycle().declareSemantic("x", f.workspace->layers().pixelLayer());
    const OperationParameters parameters = OperationParameters().setString("layer", "x");
    const StageId id = f.workspace->stages().declare(f.probe(parameters));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused,
                  "stage \"probe\" cannot run: parameter 'layer' names layer \"x\", which the stage does not "
                  "declare with readsLayer",
                  "probe");
    EXPECT_EQ(f.status(id), StageStatus::Pending);

    // Declared, it runs.
    StageDefinition declared = f.probe(parameters);
    declared.readsLayer(x);
    ASSERT_EQ(f.workspace->stages().declare(declared), id);
    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.status(id), StageStatus::Complete);

    // A name no layer has is refused the same way.
    f.workspace->stages().declare(f.probe(OperationParameters().setString("layer", "nowhere")));
    StageRunner unknown(*f.workspace, id);
    expectRefused(unknown, "parameter 'layer' names layer \"nowhere\"", "probe");
}

TEST(ObjectStage, TheRuleSeesTheWorkspaceAndTheDeclaration) {
    Fixture f;
    LabelId positive;
    ASSERT_TRUE(f.vocabulary().find("positive", positive));
    const int32_t labels = f.vocabulary().count();
    int validated = 0, prepared = 0;
    Probe probe;
    probe.validate = [&](const RuleContext& context, const StageDeclarationView& stage) {
        ++validated;
        EXPECT_STREQ(stage.stageName(), "probe");
        EXPECT_EQ(stage.selectionLayer(), f.cells);
        EXPECT_TRUE(stage.readsLayerNamed("cells")) << "the selection's layer is read";
        EXPECT_TRUE(stage.dependsOnStage("import"));
        EXPECT_FALSE(stage.dependsOnStage("nowhere"));
        EXPECT_EQ(context.layerNamed("cells"), f.cells);
        EXPECT_FALSE(context.layerNamed("nowhere").isValid());
        EXPECT_EQ(context.stageNamed("import"), f.producer);
        EXPECT_FALSE(context.stageNamed("nowhere").isValid());
    };
    probe.prepare = [&](RuleContext& context) {
        ++prepared;
        LabelResolver& resolver = context.labels();
        EXPECT_EQ(resolver.find("positive"), positive);
        EXPECT_STREQ(resolver.nameOf(positive), "positive");
        EXPECT_FALSE(resolver.find("probe-new").isValid());
        EXPECT_EQ(resolver.add("positive"), positive);
        const LabelId added = resolver.add("probe-new");
        EXPECT_EQ(resolver.add("probe-new"), added);
        EXPECT_STREQ(resolver.nameOf(added), "probe-new");
        EXPECT_EQ(f.vocabulary().origin(added), LabelOrigin::WorkspaceLocal);
    };
    StageDefinition def = f.probe();
    def.dependsOn("import");
    StageRunner runner(*f.workspace, f.workspace->stages().declare(def));
    runner.run();
    EXPECT_EQ(validated, 1);
    EXPECT_EQ(prepared, 1);
    EXPECT_EQ(runner.labelsRegistered(), 1) << "a label add() finds is not registered";
    EXPECT_EQ(f.vocabulary().count(), labels + 1);
    EXPECT_EQ(runner.objectsSkipped(), 9);
}

TEST(ObjectStage, ARuleReadsTheRuleOfAnotherStage) {
    Fixture f;
    StageRegistry& stages = f.workspace->stages();
    const StageId classes = stages.declare(classStage(f, "classes", threeClasses()));
    const StageId flag = f.declareFlag(0.45);
    int prepared = 0;
    Probe probe;
    probe.prepare = [&](RuleContext& context) {
        ++prepared;
        const char* first = nullptr;
        OperationParameters parameters;
        ASSERT_TRUE(context.stageRule(classes, first, parameters));
        EXPECT_STREQ(first, kThresholdClasses);
        EXPECT_EQ(jsonOf(parameters), jsonOf(threeClasses()));

        const char* second = nullptr;
        ASSERT_TRUE(context.stageRule(flag, second, parameters));
        EXPECT_STREQ(second, f.rule);
        EXPECT_EQ(jsonOf(parameters), jsonOf(flagParameters(0.45)));
        EXPECT_STREQ(first, kThresholdClasses) << "a later call invalidated an earlier name";

        // An import runs no rule: nothing is written.
        const char* const before = second;
        EXPECT_FALSE(context.stageRule(f.producer, second, parameters));
        EXPECT_EQ(second, before);
        EXPECT_EQ(jsonOf(parameters), jsonOf(flagParameters(0.45)));
    };
    StageRunner(*f.workspace, stages.declare(f.probe())).run();
    EXPECT_EQ(prepared, 1);
}

TEST(ObjectStage, ARuleReadsThePixelSize) {
    // The size the rule reads, or -1 when it is told there is none.
    const auto sizeRead = [](Fixture& f) {
        double read = 0.0;
        Probe probe;
        probe.prepare = [&read](RuleContext& context) {
            double size = -1.0;
            const bool known = context.pixelSizeMicrometres(size);
            EXPECT_EQ(known, size != -1.0) << "an unknown size must leave the argument unchanged";
            read = size;
        };
        StageRunner(*f.workspace, f.workspace->stages().declare(f.probe())).run();
        return read;
    };
    Fixture calibrated(Configuration::defaults(), scoredSquares(), 72.0);
    EXPECT_DOUBLE_EQ(sizeRead(calibrated), 25400.0 / 72.0);

    // The workspace's override replaces the slide's.
    const std::string path = (calibrated.dir.path() / "ws").u8string();
    calibrated.workspace->close();
    calibrated.workspace = Workspace::open(path.c_str(), calibrated.config, 0.25);
    StageRunner(*calibrated.workspace, calibrated.producer).run();  // the new size made it stale
    EXPECT_DOUBLE_EQ(sizeRead(calibrated), 0.25);

    Fixture uncalibrated;
    EXPECT_DOUBLE_EQ(sizeRead(uncalibrated), -1.0);
}

TEST(ObjectStage, ARuleThatThrowsFailsTheStage) {
    Fixture f(batchesOf(2));
    LabelId positive;
    ASSERT_TRUE(f.vocabulary().find("positive", positive));
    const AnnotationStore& notes = f.workspace->store()->annotations();
    const StageId id = f.workspace->stages().declare(f.probe());
    const auto labelIt = [positive](const ObjectView& object, AnnotationSink& sink) {
        sink.assertLabel(object.id(), positive);
        return true;
    };
    const auto expectFailed = [&](const std::string& text) {
        SCOPED_TRACE(text);
        StageRunner runner(*f.workspace, id);
        try {
            runner.run();
            ADD_FAILURE() << "the rule's exception was lost";
        } catch (const ProcessorError& e) {
            EXPECT_STREQ(e.stageName(), "probe");
            EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
        }
        EXPECT_EQ(f.status(id), StageStatus::Failed);
        EXPECT_NE(std::string(f.states().outcome(id)).find(text), std::string::npos) << f.states().outcome(id);
        EXPECT_STREQ(f.states().counters(id), "{}");
        EXPECT_EQ(notes.labelAnnotationCount(), 0) << "annotations of a failed run were kept";
        EXPECT_EQ(runner.objectsAnnotated(), 0);
        EXPECT_EQ(runner.objectsSkipped(), 0);
        EXPECT_EQ(f.objectCount(), 9);
    };

    Probe probe;
    probe.apply = labelIt;
    probe.prepare = [](RuleContext&) { throw std::runtime_error("the probe broke in prepare"); };
    expectFailed("the probe broke in prepare");

    // Five objects in, two batches of labels are committed.
    probe.prepare = nullptr;
    int applied = 0;
    probe.apply = [&](const ObjectView& object, AnnotationSink& sink) {
        if (++applied == 6) {
            EXPECT_TRUE(f.journalHolds(EventKind::ObjectsAnnotated)) << "no batch was committed before the failure";
            throw InvalidArgumentError("the probe broke in apply");
        }
        return labelIt(object, sink);
    };
    expectFailed("the probe broke in apply");

    probe.apply = labelIt;
    StageRunner(*f.workspace, id).run();
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(notes.labelAnnotationCount(), 9);
}

TEST(ObjectStage, ARuleAssertsParentEdges) {
    RegionFixture f(batchesOf(2));  // so that edges are committed during the pass
    const std::vector<ObjectId> regions = f.idsOf(f.regions);
    ASSERT_EQ(regions.size(), 2u);
    RuleContext* context = nullptr;
    ObjectId region, previous;
    Probe probe;
    probe.prepare = [&](RuleContext& given) {
        context = &given;
        const CursorPtr cursor = given.objects().query(ObjectQuery().layer(f.regions));
        ASSERT_TRUE(cursor->next());
        region = cursor->current().id();
    };
    probe.apply = [&](const ObjectView& object, AnnotationSink&) {
        ObjectId parent;
        if (previous.isValid()) {
            EXPECT_FALSE(context->parentOf(previous, parent)) << "a run sees its own edges";
        }
        context->edges().assertParent(object.id(), region);
        previous = object.id();
        return true;
    };
    StageRunner runner(*f.workspace, f.workspace->stages().declare(f.relating()));
    runner.run();
    EXPECT_EQ(region, regions.front());
    f.expectEveryCellIn(region);
    EXPECT_EQ(runner.edgesAsserted(), 9);
    EXPECT_EQ(runner.objectsAnnotated(), 9);
}

TEST(ObjectStage, RerunDiscardsTheEdgesOfTheStage) {
    RegionFixture f;
    const std::vector<ObjectId> regions = f.idsOf(f.regions);
    ASSERT_EQ(regions.size(), 2u);
    const StageId id = f.workspace->stages().declare(f.relating());
    RuleContext* context = nullptr;
    ObjectId region;
    Probe probe;
    probe.prepare = [&](RuleContext& given) { context = &given; };
    probe.apply = [&](const ObjectView& object, AnnotationSink&) {
        context->edges().assertParent(object.id(), region);
        return true;
    };
    // An edge of the first run left behind would refuse the second run's, to another region.
    for (const ObjectId next : regions) {
        region = next;
        StageRunner(*f.workspace, id).run();
        f.expectEveryCellIn(region);
    }
}

TEST(ObjectStage, ParentOfAndParentLayerAnswerFromTheStore) {
    RegionFixture f;
    const LayerId loose = f.workspace->layerLifecycle().declarePrimitive("loose");
    const std::vector<ObjectId> regions = f.idsOf(f.regions);
    const std::vector<ObjectId> cells = f.idsOf(f.cells);
    ASSERT_EQ(regions.size(), 2u);
    ASSERT_EQ(cells.size(), 9u);
    Probe probe;
    probe.prepare = [&](RuleContext& context) { context.edges().assertParent(cells.front(), regions.back()); };
    StageRunner(*f.workspace, f.workspace->stages().declare(f.relating("attach"))).run();

    int prepared = 0;
    probe.prepare = [&](RuleContext& context) {
        ++prepared;
        ObjectId parent;
        EXPECT_FALSE(context.parentOf(cells.back(), parent));
        EXPECT_FALSE(parent.isValid()) << "an unattached object must leave the argument unchanged";
        EXPECT_TRUE(context.parentOf(cells.front(), parent));
        EXPECT_EQ(parent, regions.back());

        const LayerId pixels = f.workspace->layers().pixelLayer();
        EXPECT_EQ(context.parentLayer(f.cells), f.regions);
        EXPECT_EQ(context.parentLayer(f.regions), pixels);
        EXPECT_FALSE(context.parentLayer(pixels).isValid());
        EXPECT_FALSE(context.parentLayer(loose).isValid()) << "a primitive layer has no parent";
        EXPECT_FALSE(context.parentLayer(LayerId(999)).isValid());
        EXPECT_FALSE(context.parentLayer(LayerId()).isValid());
    };
    StageDefinition def = f.relating("read");
    def.dependsOn("attach");
    StageRunner(*f.workspace, f.workspace->stages().declare(def)).run();
    EXPECT_EQ(prepared, 1);
}

TEST(ObjectStage, AFailedRunKeepsNoEdges) {
    RegionFixture f;
    const std::vector<ObjectId> regions = f.idsOf(f.regions);
    const std::vector<ObjectId> cells = f.idsOf(f.cells);
    ASSERT_EQ(regions.size(), 2u);
    ASSERT_EQ(cells.size(), 9u);
    const StageId id = f.workspace->stages().declare(f.relating());
    // The edge is still pending when the rule throws; it must not be committed afterwards.
    RuleContext* context = nullptr;
    Probe probe;
    probe.prepare = [&](RuleContext& given) {
        given.edges().assertParent(cells.front(), regions.front());
        throw InvalidArgumentError("the probe broke in prepare");
    };
    StageRunner inPrepare(*f.workspace, id);
    expectRefused(inPrepare, "the probe broke in prepare", "probe");
    EXPECT_EQ(f.status(id), StageStatus::Failed);
    EXPECT_EQ(f.edges().parentEdgeCount(), 0);

    probe.prepare = [&](RuleContext& given) { context = &given; };
    probe.apply = [&](const ObjectView& object, AnnotationSink&) -> bool {
        context->edges().assertParent(object.id(), regions.front());
        throw InvalidArgumentError("the probe broke in apply");
    };
    StageRunner inApply(*f.workspace, id);
    expectRefused(inApply, "the probe broke in apply", "probe");
    EXPECT_EQ(f.status(id), StageStatus::Failed);
    EXPECT_EQ(inApply.edgesAsserted(), 0);
    EXPECT_EQ(f.edges().parentEdgeCount(), 0);
}

TEST(ObjectStage, SelectsByALabelAnotherStageAsserted) {
    Fixture f;
    StageRunner(*f.workspace, f.declareFlag(0.65)).run();  // labels 0.7, 0.8 and 0.9
    LabelId label;
    ASSERT_TRUE(f.vocabulary().find(kLabel, label));

    StageDefinition def("second");
    def.selectsObjects(ObjectQuery().layer(f.cells).label(label))
        .objectRule(kThresholdClasses, classParameters({0.75}, {"weak", "strong"}))
        .dependsOn("flag");
    const StageId id = f.workspace->stages().declare(def);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(classesOf(f, id), (Classes{{310, "weak:0"}, {360, "strong:1"}, {410, "strong:1"}}));
    EXPECT_EQ(runner.objectsAnnotated(), 3) << "only the labelled objects are visited";
    EXPECT_EQ(runner.objectsSkipped(), 0);
}

TEST(ObjectStage, ProgressReportsVisitedOverTotal) {
    Fixture f(batchesOf(4));
    const StageId id = f.declareFlag(0.45);
    RecordReports observer;
    StageRunner(*f.workspace, id).progress(&observer).run();
    EXPECT_EQ(observer.reports,
              (std::vector<Report>{{"flag", 4.0 / 9.0, 4, 9}, {"flag", 8.0 / 9.0, 8, 9}, {"flag", 1.0, 9, 9}}));
}

TEST(ObjectStage, AnEmptySelectionCompletes) {
    Fixture f;
    const StageId id = f.workspace->stages().declare(
        f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).measurementAtLeast("score", 2.0)));
    RecordReports observer;
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).run();
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 0);
    EXPECT_EQ(observer.reports, (std::vector<Report>{{"flag", 1.0, 0, 0}}));
}

TEST(ThresholdClasses, BinsAndAssertsLabelAndClass) {
    Fixture f;
    const StageId id = f.workspace->stages().declare(classStage(f, "classes", threeClasses()));
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(classesOf(f, id), (Classes{{10, "low:0"},
                                         {60, "low:0"},
                                         {110, "low:0"},
                                         {160, "mid:1"},
                                         {210, "mid:1"},
                                         {260, "mid:1"},
                                         {310, "high:2"},
                                         {360, "high:2"},
                                         {410, "high:2"}}));
    EXPECT_EQ(runner.objectsAnnotated(), 9);
    EXPECT_EQ(runner.objectsSkipped(), 0);
    EXPECT_EQ(runner.labelsRegistered(), 3);
    for (const char* name : {"low", "mid", "high"}) {
        LabelId label;
        ASSERT_TRUE(f.vocabulary().find(name, label)) << name;
        EXPECT_EQ(f.vocabulary().origin(label), LabelOrigin::WorkspaceLocal) << name;
    }

    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_EQ(again.labelsRegistered(), 0) << "the first run registered the classes";
    EXPECT_EQ(classesOf(f, id).size(), 9u);
}

TEST(ThresholdClasses, ValueOnACutoffGoesUp) {
    Fixture f;
    const StageId id =
        f.workspace->stages().declare(classStage(f, "classes", classParameters({0.4}, {"negative", "positive"})));
    StageRunner(*f.workspace, id).run();
    const Classes classes = classesOf(f, id);
    ASSERT_EQ(classes.size(), 9u);
    EXPECT_EQ(classes.at(110), "negative:0");  // 0.3
    EXPECT_EQ(classes.at(160), "positive:1");  // 0.4
}

TEST(ThresholdClasses, MissingSkipsAndCounts) {
    Fixture f(Configuration::defaults(), scoredSquares(4));
    const StageId id = f.workspace->stages().declare(classStage(f, "classes", threeClasses()));
    StageRunner runner(*f.workspace, id);
    runner.run();
    const Classes classes = classesOf(f, id);
    EXPECT_EQ(classes.size(), 8u);
    EXPECT_EQ(classes.count(210), 0u) << "the unscored object was annotated";
    EXPECT_EQ(runner.objectsAnnotated(), 8);
    EXPECT_EQ(runner.objectsSkipped(), 1);
}

TEST(ThresholdClasses, MissingAssignsTheNamedClass) {
    Fixture f(Configuration::defaults(), scoredSquares(4));
    const StageId id =
        f.workspace->stages().declare(classStage(f, "classes", threeClasses().setString("missing", "low")));
    StageRunner runner(*f.workspace, id);
    runner.run();
    const Classes classes = classesOf(f, id);
    ASSERT_EQ(classes.size(), 9u);
    EXPECT_EQ(classes.at(210), "low:0");
    EXPECT_EQ(runner.objectsAnnotated(), 9);
    EXPECT_EQ(runner.objectsSkipped(), 0);
}

TEST(ThresholdClasses, SourceReadsTheNamedStagesAssertion) {
    Fixture f;
    StageRegistry& stages = f.workspace->stages();
    StageRunner(*f.workspace, stages.declare(classStage(f, "first", threeClasses()))).run();

    // `first` asserted `class`, which no producer wrote.
    const OperationParameters parameters =
        classParameters({1.5}, {"negative", "positive"}, "class").setString("source", "first");
    const StageId id = stages.declare(classStage(f, "second", parameters));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused,
                  "cannot run: object.threshold_classes: parameter 'source' names stage \"first\", which the stage "
                  "does not declare with dependsOn",
                  "second");

    StageDefinition declared = classStage(f, "second", parameters);
    declared.dependsOn("first");
    ASSERT_EQ(stages.declare(declared), id);
    StageRunner(*f.workspace, id).run();
    const Classes classes = classesOf(f, id);
    ASSERT_EQ(classes.size(), 9u);
    EXPECT_EQ(classes.at(110), "negative:0");
    EXPECT_EQ(classes.at(260), "negative:0");
    EXPECT_EQ(classes.at(310), "positive:1");
}

TEST(ThresholdClasses, ProducerValueIsNotReadThroughSource) {
    Fixture f;
    StageRegistry& stages = f.workspace->stages();
    StageRunner(*f.workspace, stages.declare(classStage(f, "first", threeClasses()))).run();
    // Every object has the producer's `score`; `first` asserted none.
    StageDefinition def = classStage(f, "second", threeClasses().setString("source", "first"));
    def.dependsOn("first");
    const StageId id = stages.declare(def);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_TRUE(classesOf(f, id).empty());
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 9);
}

TEST(ThresholdClasses, ValidateRefusals) {
    Fixture f;
    // The gate gives its "cannot run: <text>" to an InvalidArgumentError only.
    const auto refused = [&f](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        const StageId id = f.workspace->stages().declare(classStage(f, "classes", parameters));
        StageRunner runner(*f.workspace, id);
        expectRefused(runner, "cannot run: object.threshold_classes: parameter " + problem, "classes");
        EXPECT_EQ(f.status(id), StageStatus::Pending);
    };
    refused(classParameters({0.65, 0.35}, {"low", "mid", "high"}), "'cutoffs' must be finite and strictly ascending");
    refused(classParameters({0.35, 0.35}, {"low", "mid", "high"}), "'cutoffs' must be finite and strictly ascending");
    refused(classParameters({}, {"low"}), "'cutoffs' must hold at least one value");
    refused(classParameters({0.5}, {"low", "mid", "high"}), "'classes' must name one class more than there are cutoffs");
    refused(classParameters({0.35, 0.65}, {"low", "mid", "low"}), "'classes' must not name a class twice");
    // The vocabulary folds case, so these two would be one label.
    refused(classParameters({0.35, 0.65}, {"low", "mid", "Low"}), "'classes' must not name a class twice");
    refused(classParameters({0.5}, {"low", ""}), "'classes' must not hold an empty name");
    // `missing` could never name it.
    refused(classParameters({0.5}, {"skip", "high"}), "'classes' must not name a class \"skip\"");
    refused(classParameters({0.5}, {"low", "high"}, ""), "'measurement' must not be empty");
    refused(threeClasses().setString("missing", "none"), "'missing' must be \"skip\" or one of the classes");

    // A bag holds no NaN, so such a cut-off never reaches the rule.
    try {
        classParameters({std::numeric_limits<double>::quiet_NaN()}, {"low", "high"});
        FAIL() << "a NaN cut-off was accepted";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("'cutoffs'"), std::string::npos) << e.what();
    }
}

TEST(ThresholdClasses, RefusedRunRegistersNoLabel) {
    Fixture f;
    const int32_t labels = f.vocabulary().count();
    const StageId id =
        f.workspace->stages().declare(classStage(f, "classes", threeClasses().setString("missing", "none")));
    StageRunner runner(*f.workspace, id);
    expectRefused(runner, "'missing'", "classes");
    EXPECT_EQ(f.vocabulary().count(), labels);
}

TEST(ThresholdClasses, DescribedInTheCatalog) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRule(kThresholdClasses));
    const int32_t length = catalog.describe(kThresholdClasses, nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describe(kThresholdClasses, json.data(), length + 1), length);
    json.pop_back();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    EXPECT_STREQ(document["kind"].GetString(), "objectRule");
    const rapidjson::Value& properties = document["parameters"]["properties"];
    EXPECT_EQ(properties.MemberCount(), 5u) << json;
    for (const char* name : {"measurement", "cutoffs", "classes", "missing", "source"}) {
        EXPECT_TRUE(properties.HasMember(name)) << name;
    }
    ASSERT_TRUE(properties.HasMember("classes"));
    EXPECT_STREQ(properties["classes"]["type"].GetString(), "array");
    EXPECT_STREQ(properties["classes"]["items"]["type"].GetString(), "string");
}

TEST(ObjectStage, ARuleWritingARasterPopulatesIt) {
    RasterFixture f;
    const StageId id = f.declare(f.writingRule, OperationParameters(), f.r);
    EXPECT_FALSE(f.rasters().isPopulated(f.r));
    StageRunner(*f.workspace, id).run();

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    ASSERT_TRUE(f.rasters().isPopulated(f.r));
    EXPECT_EQ(f.rasters().writtenAtLevel(f.r), 0);
    EXPECT_EQ(f.sampleOfR(), 7.0);
}

TEST(ObjectStage, AStageWritingARasterItsRuleDoesNotIsRefused) {
    RasterFixture f;
    const StageId id = f.declare(f.rule, flagParameters(0.45), f.r);
    StageRunner runner(*f.workspace, id);
    expectRefused(runner, "stage \"s\" cannot run: writes raster \"r\", which object.test.flag does not write", "s");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_FALSE(f.rasters().isPopulated(f.r));
}

TEST(ObjectStage, ARuleWritingARasterTheStageDoesNotDeclareIsRefused) {
    RasterFixture f;
    StageDefinition def("s");
    def.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(f.writingRule, OperationParameters());
    const StageId id = f.workspace->stages().declare(def);
    StageRunner runner(*f.workspace, id);
    expectRefused(runner,
                  "stage \"s\" cannot run: object.test.raster writes a raster, which the stage does not declare "
                  "with writesRaster",
                  "s");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_FALSE(f.rasters().isPopulated(f.r));
}

TEST(ObjectStage, ARasterOfAnotherFormatIsRefused) {
    RasterFixture f;
    const StageId id = f.declare(f.writingRule, OperationParameters(), f.i32);
    StageRunner runner(*f.workspace, id);
    expectRefused(runner,
                  "stage \"s\" cannot run: raster \"i32\" is Int32 with 1 plane; object.test.raster writes Float64 "
                  "with 1 plane",
                  "s");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_FALSE(f.rasters().isPopulated(f.i32));
}

TEST(ObjectStage, ARerunReplacesTheRaster) {
    RasterFixture f;
    const StageId id = f.declare(f.writingRule, OperationParameters(), f.r);
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.sampleOfR(), 7.0);

    ASSERT_EQ(f.declare(f.writingRule, OperationParameters().setDouble("value", 9.0), f.r), id);
    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_TRUE(again.isRerun());
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.sampleOfR(), 9.0);
}

TEST(ObjectStage, AFailureInFinishLeavesNoRaster) {
    RasterFixture f;
    const StageId id = f.declare(f.writingRule, OperationParameters(), f.r);
    StageRunner(*f.workspace, id).run();
    ASSERT_TRUE(f.rasters().isPopulated(f.r));
    const fs::path directory = fs::u8path(f.rasters().directory());
    ASSERT_FALSE(fs::is_empty(directory));

    f.declare(f.writingRule, OperationParameters().setBool("failInFinish", true), f.r);
    StageRunner failing(*f.workspace, id);
    expectRefused(failing, "object.test.raster: failed in finish", "s");
    EXPECT_EQ(f.status(id), StageStatus::Failed);
    EXPECT_FALSE(f.rasters().isPopulated(f.r));
    EXPECT_EQ(f.sampleOfR(), 0.0);
    // Neither the good run's file nor the spool of the tile the failed run wrote is left.
    EXPECT_TRUE(fs::is_empty(directory));
}
