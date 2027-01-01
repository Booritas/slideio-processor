// Requirements: UR-CLS-2, UR-STG-14
// The built-in rule object.score run by StageRunner: the cells whose anchor a region holds are
// counted by the class another stage asserted, and the scores are asserted on the region.
#include "common/temp_path.hpp"
#include "core/fake_object_source.hpp"
#include "pipeline/test_support/test_rules.hpp"
#include "workspace/support/null_edge_sink.hpp"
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
#include <slideio/processor/reporting/scores.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kScore = "object.score";
constexpr const char* kCopyClass = "object.test.copy_class";

// Asserts the producer's measurement `odd` as `class`, for class values no classifier gives;
// skips an object without one.
class CopyClassRule : public ObjectRule {
public:
    const char* name() const noexcept override { return kCopyClass; }
    void validate(const RuleContext&, const StageDeclarationView&) override {}
    void prepare(RuleContext&, const ObjectQuery&) override {}
    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        double value = 0.0;
        if (!object.measurement("odd", value)) return false;
        sink.assertMeasurement(object.id(), "class", value, MeasurementUnit::Dimensionless);
        return true;
    }
};

class CopyClassRuleFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kCopyClass; }
    ObjectRulePtr create(const OperationParameters&) const override { return std::make_unique<CopyClassRule>(); }
    const char* description() const override { return "Copies `odd` to `class`."; }
    void forEachParameter(void (*)(const ParameterDescriptor&, void*), void*) const override {}
    const char* correctnessReference() const override { return "Analytic"; }
};

// A cell: a 10 x 10 square with its top-left corner, which is its anchor, at (x, y).
struct Cell {
    int x;
    int y;
    std::string properties;
};

std::string scoreOf(const char* value) { return std::string(R"("measurements.score":)") + value; }
std::string oddClass(const char* value) { return std::string(R"("measurements.odd":)") + value; }

// The cells of the regions below, and one at (450, 450) that no region holds.
std::vector<Cell> scoredCells() {
    std::vector<Cell> cells;
    const char* const row[] = {"0.1", "0.1", "0.1", "0.1", "0.3", "0.3", "0.6", "0.6", "0.9", "0.9"};
    for (int i = 0; i < 10; ++i) cells.push_back({10 + 18 * i, 10, scoreOf(row[i])});  // R1
    for (int x : {60, 80, 100, 120}) cells.push_back({x, 100, scoreOf("0.9")});        // R3, so R1 too
    for (int x : {10, 30, 50}) cells.push_back({x, 250, scoreOf("0.1")});              // R4
    for (int x : {250, 270}) cells.push_back({x, 50, ""});                             // R2, unscored
    for (int at : {260, 300}) cells.push_back({at, at, scoreOf("0.9")});               // the hole of R5
    cells.push_back({220, 220, scoreOf("0.3")});                                       // R5
    cells.push_back({450, 450, scoreOf("0.9")});
    return cells;
}

// The closed ring of a rectangle.
std::string ring(int x0, int y0, int x1, int y1) {
    const auto point = [](int x, int y) { return "[" + std::to_string(x) + "," + std::to_string(y) + "]"; };
    return "[" + point(x0, y0) + "," + point(x1, y0) + "," + point(x1, y1) + "," + point(x0, y1) + "," +
           point(x0, y0) + "]";
}

std::string feature(const std::string& rings, const std::string& properties = "") {
    return R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[)" + rings + R"(]},"properties":{)" +
           properties + "}}";
}

std::string collection(const std::vector<std::string>& features) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < features.size(); ++i) out += (i == 0 ? "" : ",") + features[i];
    return out + "]}";
}

// The anchors of the regions, by which the tests name them.
constexpr Point64 kR1{0, 0};
constexpr Point64 kR2{200, 0};
constexpr Point64 kR3{50, 50};
constexpr Point64 kR4{0, 200};
constexpr Point64 kR5{200, 200};

std::string regionFeatures() {
    return collection({feature(ring(0, 0, 200, 200)), feature(ring(200, 0, 400, 200)),
                       feature(ring(50, 50, 150, 150)), feature(ring(0, 200, 200, 400)),
                       feature(ring(200, 200, 400, 400) + "," + ring(250, 250, 350, 350))});
}

OperationParameters scoreParameters(int64_t bins = 4, const char* prefix = "ki67") {
    return OperationParameters()
        .setString("cells", "cells")
        .setString("classes", "classify")
        .setInt("bins", bins)
        .setString("prefix", prefix);
}

using Figures = std::map<std::string, double>;

// A workspace with the layers `cells` and `regions`, imported.
struct Fixture {
    explicit Fixture(const std::vector<Cell>& squares = scoredCells()) {
        testing_support::registerRuleOnce(std::make_shared<CopyClassRuleFactory>());
        fs::create_directories(dir.path());
        const fs::path slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 0);
        workspace = Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0,
                                      Configuration::defaults());
        std::vector<std::string> features;
        for (const Cell& c : squares) features.push_back(feature(ring(c.x, c.y, c.x + 10, c.y + 10), c.properties));
        cells = import("cells", collection(features));
        regions = import("regions", regionFeatures());
    }
    ~Fixture() { workspace->close(); }

    // Declares a layer and fills it from the features.
    LayerId import(const std::string& name, const std::string& features) {
        const LayerId layer =
            workspace->layerLifecycle().declareSemantic(name.c_str(), workspace->layers().pixelLayer());
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), features);
        StageDefinition def(("import-" + name).c_str());
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, path.c_str());
        StageRunner(*workspace, workspace->stages().declare(def)).run();
        return layer;
    }

    // Declares and runs the stage `classify` over the cells, with four classes unless told otherwise.
    StageId classify(const std::vector<double>& cutoffs = {0.25, 0.5, 0.75},
                     const std::vector<const char*>& classes = {"negative", "weak", "moderate", "strong"}) {
        StageDefinition def("classify");
        def.selectsObjects(ObjectQuery().layer(cells))
            .objectRule("object.threshold_classes",
                        OperationParameters()
                            .setString("measurement", "score")
                            .setDoubleArray("cutoffs", cutoffs.data(), static_cast<int32_t>(cutoffs.size()))
                            .setStringArray("classes", classes.data(), static_cast<int32_t>(classes.size())));
        const StageId id = workspace->stages().declare(def);
        StageRunner(*workspace, id).run();
        return id;
    }

    // A stage that scores the objects of a layer, reading and depending on nothing declared yet.
    StageDefinition bare(const OperationParameters& parameters, LayerId layer, const char* name = "score") {
        StageDefinition def(name);
        def.selectsObjects(ObjectQuery().layer(layer)).objectRule(kScore, parameters);
        return def;
    }
    // The stage as it should be declared, over the regions.
    StageDefinition score(const OperationParameters& parameters = scoreParameters(), const char* name = "score") {
        StageDefinition def = bare(parameters, regions, name);
        def.readsLayer(cells).dependsOn("classify");
        return def;
    }
    StageId declare(const StageDefinition& def) { return workspace->stages().declare(def); }

    // The object of a layer with that anchor.
    ObjectId objectAt(LayerId layer, Point64 anchor) {
        const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(layer));
        while (cursor->next()) {
            const Point64 at = cursor->current().geometry().anchor();
            if (at.x == anchor.x && at.y == anchor.y) return cursor->current().id();
        }
        ADD_FAILURE() << "no object at (" << anchor.x << ", " << anchor.y << ")";
        return ObjectId();
    }

    // Every measurement the stage asserted on a region, by name.
    Figures figures(StageId stage, Point64 anchor) { return figures(stage, regions, anchor); }
    Figures figures(StageId stage, LayerId layer, Point64 anchor) {
        const StorePtr store = workspace->store();
        const AnnotationStore& notes = store->annotations();
        const ObjectId id = objectAt(layer, anchor);
        Figures out;
        for (int32_t i = 0; i < notes.assertedMeasurementCount(id); ++i) {
            if (notes.measurementAssertedBy(id, i) != stage) continue;
            const Measurement figure = notes.assertedMeasurementAt(id, i);
            EXPECT_EQ(figure.unit(), MeasurementUnit::Dimensionless) << figure.name();
            out[figure.name()] = figure.value();
        }
        return out;
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId cells;
    LayerId regions;
};

// The same names, and the values as EXPECT_DOUBLE_EQ compares them.
void expectFigures(const Figures& actual, const Figures& expected, const char* region) {
    SCOPED_TRACE(region);
    for (const auto& [name, value] : expected) {
        const auto found = actual.find(name);
        if (found == actual.end()) {
            ADD_FAILURE() << name << " was not asserted";
        } else {
            EXPECT_DOUBLE_EQ(found->second, value) << name;
        }
    }
    for (const auto& figure : actual) EXPECT_EQ(expected.count(figure.first), 1u) << figure.first << " was asserted";
}

// The figures of a region scored in four bins.
Figures fourBins(double cells, double unclassified, double positive, double positivity, double hScore, double allred,
                 const std::string& prefix = "ki67") {
    return {{prefix + ".cells", cells},           {prefix + ".unclassified", unclassified},
            {prefix + ".positive", positive},     {prefix + ".positivity", positivity},
            {prefix + ".h_score", hScore},        {prefix + ".allred", allred}};
}

Figures countsOnly(double cells, double unclassified) {
    return {{"ki67.cells", cells}, {"ki67.unclassified", unclassified}};
}

void expectAllRegions(Fixture& f, StageId id) {
    expectFigures(f.figures(id, kR1), fourBins(14, 0, 10, 10.0 / 14.0, 2400.0 / 14.0, 7), "R1");
    expectFigures(f.figures(id, kR2), countsOnly(0, 2), "R2");
    expectFigures(f.figures(id, kR3), fourBins(4, 0, 4, 1, 300, 8), "R3");
    expectFigures(f.figures(id, kR4), fourBins(3, 0, 0, 0, 0, 0), "R4");
    expectFigures(f.figures(id, kR5), fourBins(1, 0, 1, 1, 100, 6), "R5");
}

// Runs the stage `score`, expecting a StageError whose text holds `text`.
void expectRefused(Fixture& f, StageId id, const std::string& text) {
    SCOPED_TRACE(text);
    StageRunner runner(*f.workspace, id);
    try {
        runner.run();
        ADD_FAILURE() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "score");
        EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
    }
}

// Calls Workspace::scoreSummary over the cells, expecting an InvalidArgumentError with that text.
void expectSummaryRefused(Fixture& f, StageId classes, int32_t bins, const char* classMeasurement,
                          const std::string& text) {
    SCOPED_TRACE(text);
    try {
        f.workspace->scoreSummary(ObjectQuery().layer(f.cells), classes, bins, 1, classMeasurement);
        ADD_FAILURE() << "no InvalidArgumentError";
    } catch (const InvalidArgumentError& e) {
        EXPECT_EQ(std::string(e.what()), text);
    }
}

// A context over cells in memory that cancels its own token when the rule views the cell
// numbered `cancelAt`, so that the cancellation arrives inside a region.
class CancellingContext : public RuleContext {
public:
    CancellingContext(ObjectSource& cells, const AnnotationStore& notes, int64_t cancelAt)
        : cells_(cells), notes_(notes), cancelAt_(cancelAt), token_(source_.token()) {}
    ObjectSource& objects() const override { return cells_; }
    ObjectView view(const ObjectRecord& record) const override {
        if (++viewed_ == cancelAt_) source_.cancel();
        return ObjectView(record, notes_);
    }
    LabelResolver& labels() override { throw InvalidArgumentError("the rule uses no labels"); }
    StageId stageNamed(const char*) const override { return StageId(1); }
    LayerId layerNamed(const char*) const override { return LayerId(1); }
    bool stageRule(StageId, const char*&, OperationParameters&) const override { return false; }
    bool pixelSizeMicrometres(double&) const override { return false; }
    const CancellationToken& cancellation() const override { return token_; }
    EdgeSink& edges() override { return edges_; }
    LayerId parentLayer(LayerId) const override { return LayerId(); }
    bool parentOf(ObjectId, ObjectId&) const override { return false; }
    RasterSink* raster() override { return nullptr; }
    Rect64 sceneRect() const override { return {0, 0, 0, 0}; }
    int64_t memoryCeilingBytes() const override { return int64_t(2) << 30; }
    int64_t viewed() const { return viewed_; }

private:
    ObjectSource& cells_;
    const AnnotationStore& notes_;
    int64_t cancelAt_;
    mutable CancellationSource source_;
    CancellationToken token_;
    mutable int64_t viewed_ = 0;
    testing_support::NullEdgeSink edges_;
};

class CountingSink : public AnnotationSink {
public:
    void assertLabel(ObjectId, LabelId) override { ++count_; }
    void assertMeasurement(ObjectId, const char*, double, MeasurementUnit) override { ++count_; }
    void flush() override {}
    int64_t assertedCount() const override { return count_; }

private:
    int64_t count_ = 0;
};

}  // namespace

TEST(ObjectScore, ScoresEveryRegionAgainstHandValues) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score());
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.workspace->stages().status(id), StageStatus::Complete);
    expectAllRegions(f, id);
    EXPECT_EQ(runner.objectsAnnotated(), 4);
    EXPECT_EQ(runner.objectsSkipped(), 1);
}

TEST(ObjectScore, MinimumCellsWithholdsTheScores) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score(scoreParameters().setInt("minimumCells", 5)));
    StageRunner runner(*f.workspace, id);
    runner.run();
    expectFigures(f.figures(id, kR1), fourBins(14, 0, 10, 10.0 / 14.0, 2400.0 / 14.0, 7), "R1");
    expectFigures(f.figures(id, kR2), countsOnly(0, 2), "R2");
    expectFigures(f.figures(id, kR3), countsOnly(4, 0), "R3");
    expectFigures(f.figures(id, kR4), countsOnly(3, 0), "R4");
    expectFigures(f.figures(id, kR5), countsOnly(1, 0), "R5");
    EXPECT_EQ(runner.objectsAnnotated(), 1);
    EXPECT_EQ(runner.objectsSkipped(), 4);

    // With no minimum a region without a classified cell is scored, but it has no ratio to assert.
    ASSERT_EQ(f.declare(f.score(scoreParameters().setInt("minimumCells", 0))), id);
    StageRunner(*f.workspace, id).run();
    expectFigures(f.figures(id, kR2), {{"ki67.cells", 0}, {"ki67.unclassified", 2}, {"ki67.positive", 0}}, "R2");
}

TEST(ObjectScore, TwoBinsGiveOnlyPositivity) {
    Fixture f;
    f.classify({0.5}, {"neg", "pos"});
    const StageId id = f.declare(f.score(scoreParameters(2)));
    StageRunner(*f.workspace, id).run();
    expectFigures(f.figures(id, kR1),
                  {{"ki67.cells", 14}, {"ki67.unclassified", 0}, {"ki67.positive", 8}, {"ki67.positivity", 8.0 / 14.0}},
                  "R1");
}

TEST(ObjectScore, PositiveFromShiftsThePositiveSet) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score(scoreParameters().setInt("positiveFrom", 2)));
    StageRunner(*f.workspace, id).run();
    expectFigures(f.figures(id, kR1), fourBins(14, 0, 8, 8.0 / 14.0, 2400.0 / 14.0, 7), "R1");
}

TEST(ObjectScore, TheRuleCountsOutOfRangeClassesAsUnclassified) {
    // One cell of R1 and the three of R4, the last without a class.
    Fixture f({{10, 10, oddClass("1.5")}, {10, 250, oddClass("-1")}, {30, 250, oddClass("4")}, {50, 250, ""}});
    StageDefinition odd("odd");
    odd.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(kCopyClass, OperationParameters());
    StageRunner(*f.workspace, f.declare(odd)).run();

    StageDefinition def = f.bare(scoreParameters().setString("classes", "odd"), f.regions);
    def.readsLayer(f.cells).dependsOn("odd");
    const StageId id = f.declare(def);
    StageRunner runner(*f.workspace, id);
    runner.run();
    expectFigures(f.figures(id, kR1), fourBins(1, 0, 1, 1, 100, 6), "R1");  // 1.5 is in bin 1
    expectFigures(f.figures(id, kR4), countsOnly(0, 3), "R4");
    EXPECT_EQ(runner.objectsAnnotated(), 1);
    EXPECT_EQ(runner.objectsSkipped(), 4);
}

TEST(ObjectScore, CellsInARegionsHoleAreNotCounted) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score());
    StageRunner(*f.workspace, id).run();
    expectFigures(f.figures(id, kR5), fourBins(1, 0, 1, 1, 100, 6), "R5");
}

TEST(ObjectScore, TwoPrefixesCoexistOnARegion) {
    Fixture f;
    f.classify();
    const StageId ki67 = f.declare(f.score());
    const StageId pr = f.declare(f.score(scoreParameters(4, "pr"), "score-pr"));
    StageRunner(*f.workspace, ki67).run();
    StageRunner(*f.workspace, pr).run();
    expectFigures(f.figures(ki67, kR1), fourBins(14, 0, 10, 10.0 / 14.0, 2400.0 / 14.0, 7), "R1 ki67");
    expectFigures(f.figures(pr, kR1), fourBins(14, 0, 10, 10.0 / 14.0, 2400.0 / 14.0, 7, "pr"), "R1 pr");
}

TEST(ObjectScore, BinsMismatchIsRefusedAtTheGate) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score(scoreParameters(2)));
    expectRefused(f, id, "object.score: parameter 'bins' is 2 but stage \"classify\" produces 4 bins");
    EXPECT_EQ(f.workspace->stages().status(id), StageStatus::Pending);
    for (const Point64 region : {kR1, kR2, kR3, kR4, kR5}) EXPECT_TRUE(f.figures(id, region).empty());
}

TEST(ObjectScore, AClassMeasurementTheClassifierDoesNotAssertIsRefusedAtTheGate) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score(scoreParameters().setString("classMeasurement", "grade")));
    expectRefused(f, id,
                  "object.score: parameter 'classMeasurement' is \"grade\" but stage \"classify\" asserts \"class\"");
    EXPECT_EQ(f.workspace->stages().status(id), StageStatus::Pending);
    for (const Point64 region : {kR1, kR2, kR3, kR4, kR5}) EXPECT_TRUE(f.figures(id, region).empty());
}

TEST(ObjectScore, ACancelledTokenStopsTheRun) {
    Fixture f;
    f.classify();
    const StageId id = f.declare(f.score());
    CancellationSource source;
    source.cancel();
    StageRunner runner(*f.workspace, id);
    runner.cancellation(source.token());
    try {
        runner.run();
        ADD_FAILURE() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "score");
    }
    EXPECT_EQ(f.workspace->stages().status(id), StageStatus::Pending);
    for (const Point64 region : {kR1, kR2, kR3, kR4, kR5}) EXPECT_TRUE(f.figures(id, region).empty());
}

TEST(ObjectScore, CancellationInsideARegionStopsTheCount) {
    Fixture f;
    constexpr int64_t kCells = 10000;
    FakeObjectSource cells(std::vector<ObjectRecord>(static_cast<size_t>(kCells), rec(1, 10, 10, 10)));
    const StorePtr store = f.workspace->store();
    CancellingContext context(cells, store->annotations(), 100);
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kScore, scoreParameters());
    rule->prepare(context, ObjectQuery());
    const ObjectRecord region = rec(2, 0, 0, 200);
    CountingSink sink;
    EXPECT_THROW(rule->apply(context.view(region), sink), CancelledError);
    EXPECT_GE(context.viewed(), 100);
    EXPECT_LE(context.viewed(), 4097) << "the count went on after the cancellation";
    EXPECT_EQ(sink.assertedCount(), 0);
}

TEST(ObjectScore, UndeclaredCellsOrClassesAreRefusedAtTheGate) {
    Fixture f;
    f.classify();
    f.workspace->layerLifecycle().declareSemantic("other", f.workspace->layers().pixelLayer());
    const auto refused = [&f](const StageDefinition& def, const std::string& text) {
        const StageId id = f.declare(def);
        expectRefused(f, id, text);
        EXPECT_EQ(f.workspace->stages().status(id), StageStatus::Pending) << text;
    };

    StageDefinition unread = f.bare(scoreParameters(), f.regions);
    unread.dependsOn("classify");
    refused(unread, "cannot run: object.score: parameter 'cells' names layer \"cells\", which the stage does not "
                    "declare with readsLayer");
    refused(f.score(scoreParameters().setString("cells", "other")),
            "cannot run: object.score: parameter 'cells' names layer \"other\", which the stage does not declare "
            "with readsLayer");
    refused(f.score(scoreParameters().setString("cells", "regions")),
            "cannot run: object.score: parameter 'cells' names layer \"regions\", which is the layer the stage "
            "selects");
    StageDefinition independent = f.bare(scoreParameters(), f.regions);
    independent.readsLayer(f.cells);
    refused(independent, "cannot run: object.score: parameter 'classes' names stage \"classify\", which the stage "
                         "does not declare with dependsOn");
    // The runner refuses a dependency no stage has before it asks the rule.
    StageDefinition unknown = f.bare(scoreParameters().setString("classes", "nowhere"), f.regions);
    unknown.readsLayer(f.cells).dependsOn("nowhere");
    refused(unknown, "cannot run: its dependency \"nowhere\" is not declared");
}

TEST(ObjectScore, CreateRefusals) {
    const auto refused = [](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        try {
            OperationCatalog::instance().createRule(kScore, parameters);
            ADD_FAILURE() << "the parameters were accepted";
        } catch (const InvalidArgumentError& e) {
            EXPECT_NE(std::string(e.what()).find("object.score: parameter " + problem), std::string::npos) << e.what();
        }
    };
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(kScore, scoreParameters()));
    for (const char* key : {"cells", "classes", "classMeasurement", "prefix"}) {
        refused(scoreParameters().setString(key, ""), "'" + std::string(key) + "' must not be empty");
    }
    refused(scoreParameters().setString("prefix", "ki67."), "'prefix' must not end with a dot");
    // The last would be 4 in 32 bits.
    for (const int64_t bins : {int64_t{0}, int64_t{3}, int64_t{5}, (int64_t{1} << 32) + 4}) {
        refused(scoreParameters(bins), "'bins' must be 2 or 4");
    }
    for (const int64_t from : {int64_t{0}, int64_t{4}}) {
        refused(scoreParameters().setInt("positiveFrom", from), "'positiveFrom' must be at least 1 and below bins");
    }
    refused(scoreParameters(2).setInt("positiveFrom", 2), "'positiveFrom' must be at least 1 and below bins");
    refused(scoreParameters().setInt("minimumCells", -1), "'minimumCells' must not be negative");
    refused(scoreParameters().setInt("minimumCells", int64_t{1} << 32), "'minimumCells' must be at most 2147483647");

    refused(OperationParameters().setString("classes", "c").setInt("bins", 4).setString("prefix", "p"),
            "'cells' is required");
    refused(OperationParameters().setString("cells", "c").setInt("bins", 4).setString("prefix", "p"),
            "'classes' is required");
    refused(OperationParameters().setString("cells", "c").setString("classes", "c").setString("prefix", "p"),
            "'bins' is required");
    refused(OperationParameters().setString("cells", "c").setString("classes", "c").setInt("bins", 4),
            "'prefix' is required");
}

TEST(ObjectScore, GoesStaleWhenTheClassifierReruns) {
    Fixture f;
    const StageId classes = f.classify();
    const StageId id = f.declare(f.score());
    const StageRegistry& stages = f.workspace->stages();
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));

    StageRunner(*f.workspace, classes).run();
    EXPECT_TRUE(stages.isStale(id));
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    expectAllRegions(f, id);
}

TEST(ObjectScore, TheSummaryEqualsTheWholeLayerRegion) {
    Fixture f;
    const StageId classes = f.classify();
    const LayerId slide = f.import("slide", collection({feature(ring(0, 0, 600, 600))}));
    StageDefinition def = f.bare(scoreParameters(), slide);
    def.readsLayer(f.cells).dependsOn("classify");
    const StageId id = f.declare(def);
    StageRunner(*f.workspace, id).run();

    const Figures region = f.figures(id, slide, {0, 0});
    expectFigures(region, fourBins(21, 2, 14, 14.0 / 21.0, 3400.0 / 21.0, 6), "the slide");
    const ScoreSummary summary =
        scoreSummary(*f.workspace->store(), ObjectQuery().layer(f.cells), classes, 4, 1);
    expectFigures(region,
                  fourBins(static_cast<double>(summary.cells()), static_cast<double>(summary.unclassified()),
                           static_cast<double>(summary.positive()), summary.positivity(), summary.hScore(),
                           summary.allred()),
                  "the summary");
}

TEST(ObjectScore, WorkspaceScoreSummaryMatchesTheFreeFunction) {
    Fixture f;
    const StageId classes = f.classify();
    const ObjectQuery cells = ObjectQuery().layer(f.cells);
    const ScoreSummary expected = scoreSummary(*f.workspace->store(), cells, classes, 4, 2);
    const ScoreSummary summary = f.workspace->scoreSummary(cells, classes, 4, 2);
    EXPECT_EQ(summary.bins(), 4);
    EXPECT_EQ(summary.positiveFrom(), 2);
    EXPECT_EQ(summary.cells(), 21);
    for (int32_t b = 0; b < 4; ++b) EXPECT_EQ(summary.binCount(b), expected.binCount(b)) << b;
    EXPECT_EQ(summary.unclassified(), expected.unclassified());
    EXPECT_EQ(summary.positive(), expected.positive());
    EXPECT_DOUBLE_EQ(summary.positivity(), expected.positivity());
    EXPECT_DOUBLE_EQ(summary.hScore(), expected.hScore());
    EXPECT_DOUBLE_EQ(summary.allred(), expected.allred());
    EXPECT_STREQ(summary.classifier(), "classify");
    EXPECT_STREQ(summary.classMeasurement(), "class");

    CancellationSource source;
    source.cancel();
    EXPECT_THROW(f.workspace->scoreSummary(cells, classes, 4, 2, "class", source.token()), CancelledError);
}

TEST(ObjectScore, WorkspaceScoreSummaryRefusesAMismatchedClassifier) {
    Fixture f;
    const StageId classes = f.classify();
    expectSummaryRefused(f, classes, 2, "class",
                         "Workspace::scoreSummary: bins is 2 but stage \"classify\" produces 4 bins");
    expectSummaryRefused(f, classes, 4, "grade",
                         "Workspace::scoreSummary: classMeasurement is \"grade\" but stage \"classify\" asserts "
                         "\"class\"");
}

TEST(ObjectScore, OtherClassifiersAreNotChecked) {
    // A stage without an object rule: it asserted no class, so no cell has one.
    Fixture f;
    StageId import;
    ASSERT_TRUE(f.workspace->stages().find("import-cells", import));
    const ObjectQuery cells = ObjectQuery().layer(f.cells);
    for (const char* measurement : {"class", "grade"}) {
        const ScoreSummary summary = f.workspace->scoreSummary(cells, import, 2, 1, measurement);
        EXPECT_EQ(summary.cells(), 0) << measurement;
        EXPECT_EQ(summary.unclassified(), 23) << measurement;
        EXPECT_FALSE(summary.scored()) << measurement;
    }

    // Another rule: what it asserts is not known.
    StageDefinition odd("odd");
    odd.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(kCopyClass, OperationParameters());
    const StageId other = f.declare(odd);
    StageRunner(*f.workspace, other).run();
    for (const int32_t bins : {2, 4}) {
        EXPECT_EQ(f.workspace->scoreSummary(cells, other, bins, 1).unclassified(), 23) << bins;
    }
}

TEST(ObjectScore, WorkspaceScoreSummaryRefusals) {
    Fixture f;
    const StageId classes = f.classify();
    for (const StageId unknown : {StageId(), StageId(999)}) {
        expectSummaryRefused(f, unknown, 4, "class", "Workspace::scoreSummary: classes is not a declared stage");
    }
    // A bins other than 2 or 4, or an empty classMeasurement, is the free function's to refuse, before the
    // classifier is compared.
    expectSummaryRefused(f, classes, 3, "class", "scoreSummary: bins must be 2 or 4");
    for (const char* none : {static_cast<const char*>(nullptr), ""}) {
        expectSummaryRefused(f, classes, 4, none, "scoreSummary: classMeasurement must not be empty");
    }

    f.workspace->close();
    EXPECT_THROW(f.workspace->scoreSummary(ObjectQuery().layer(f.cells), classes, 4, 1), IoError);
}

TEST(ObjectScore, DescribedInTheCatalog) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRule(kScore));
    const int32_t length = catalog.describe(kScore, nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describe(kScore, json.data(), length + 1), length);
    json.pop_back();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    EXPECT_STREQ(document["kind"].GetString(), "objectRule");
    const rapidjson::Value& properties = document["parameters"]["properties"];
    EXPECT_EQ(properties.MemberCount(), 7u) << json;
    for (const char* name :
         {"cells", "classes", "classMeasurement", "bins", "positiveFrom", "prefix", "minimumCells"}) {
        EXPECT_TRUE(properties.HasMember(name)) << name;
    }
    ASSERT_TRUE(properties.HasMember("bins"));
    EXPECT_STREQ(properties["bins"]["type"].GetString(), "integer");
}
