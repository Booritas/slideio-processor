// Requirements: UR-SPA-4, UR-RES-5, UR-STG-14
// The built-in rule object.overlap run by StageRunner: each selected object is compared with the
// objects of another layer, and how many overlap it, the intersection over union with the best of
// them, that one's share of the object and the share of the object that all of them cover are
// asserted.
#include "common/temp_path.hpp"
#include "core/fake_object_source.hpp"
#include "workspace/support/null_edge_sink.hpp"
#include "workspace/support/random_shapes.hpp"
#include "workspace/support/test_slide.hpp"

#include <workspace/rules/detail/overlap_testing.hpp>
#include <workspace/rules/detail/pixel_runs.hpp>

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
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

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::Outline;
using testing_support::RandomShapes;
using testing_support::rectangle;
using testing_support::Shape;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kOverlap = "object.overlap";

// The selected object of most tests: 10 x 10 pixels, its anchor at the origin.
constexpr Point64 kOrigin{0, 0};
Shape square() { return {rectangle(0, 0, 10, 10)}; }

// `properties` holds the members of each feature's properties object; empty for none.
std::string collection(const std::vector<Shape>& shapes, const std::vector<std::string>& properties) {
    const auto point = [](const Point64& p) { return "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "]"; };
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < shapes.size(); ++i) {
        out += i > 0 ? "," : "";
        out += R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[)";
        for (size_t ring = 0; ring < shapes[i].size(); ++ring) {
            out += ring > 0 ? ",[" : "[";
            for (const Point64& p : shapes[i][ring]) out += point(p) + ",";
            out += point(shapes[i][ring].front()) + "]";
        }
        out += R"(]},"properties":{)" + (properties.empty() ? std::string() : properties[i]) + "}}";
    }
    return out + "]}";
}

OperationParameters overlapping(const char* layer = "b") { return OperationParameters().setString("layer", layer); }

// Counts the objects of `b` the stage `classify` called `label`.
OperationParameters classOverlapping(const char* label = "large") {
    return overlapping().setString("label", label).setString("labelledBy", "classify");
}

// The producer measurement `area`.
std::string areaOf(int64_t area) { return R"("measurements.area":)" + std::to_string(area); }

// A QuPath-shaped classification property, which gives the object its own label.
std::string qupathClass(const std::string& name) {
    return R"("objectType":"annotation","classification":{"name":")" + name + R"(","color":[200,0,0]})";
}

struct Figure {
    double value;
    MeasurementUnit unit;
};
using Figures = std::map<std::string, Figure>;

Figures measured(double count, double iou, double fraction, double covered, const std::string& prefix = "overlap") {
    return {{prefix + ".count", {count, MeasurementUnit::Dimensionless}},
            {prefix + ".iou", {iou, MeasurementUnit::Dimensionless}},
            {prefix + ".fraction", {fraction, MeasurementUnit::Dimensionless}},
            {prefix + ".covered", {covered, MeasurementUnit::Dimensionless}}};
}
Figures zeros() { return measured(0, 0, 0, 0); }

// The same names and units, and the values as EXPECT_DOUBLE_EQ compares them.
void expectFigures(const Figures& actual, const Figures& expected) {
    for (const auto& [name, figure] : expected) {
        const auto at = actual.find(name);
        if (at == actual.end()) {
            ADD_FAILURE() << name << " was not asserted";
            continue;
        }
        EXPECT_DOUBLE_EQ(at->second.value, figure.value) << name;
        EXPECT_EQ(at->second.unit, figure.unit) << name;
    }
    for (const auto& figure : actual) EXPECT_EQ(expected.count(figure.first), 1u) << figure.first << " was asserted";
}

// A vocabulary without labels.
class NoLabels : public LabelResolver {
public:
    LabelId find(const char*) const override { return LabelId(); }
    LabelId add(const char*) override { throw InvalidArgumentError("the rule adds no label"); }
    const char* nameOf(LabelId) const override { return ""; }
};

// A context over objects in memory, whose other layer is layer 1. It cancels its own token when the
// rule asks for the token for the `cancelAt`th time; 0 for never.
class MemoryContext : public RuleContext {
public:
    MemoryContext(ObjectSource& objects, const AnnotationStore& notes)
        : objects_(objects), notes_(notes), token_(source_.token()) {}
    ObjectSource& objects() const override { return objects_; }
    ObjectView view(const ObjectRecord& record) const override { return ObjectView(record, notes_); }
    LabelResolver& labels() override { return labels_; }
    StageId stageNamed(const char*) const override { return StageId(); }
    LayerId layerNamed(const char*) const override { return LayerId(1); }
    bool stageRule(StageId, const char*&, OperationParameters&) const override { return false; }
    bool pixelSizeMicrometres(double&) const override { return false; }
    const CancellationToken& cancellation() const override {
        if (++asked == cancelAt) source_.cancel();
        return token_;
    }
    EdgeSink& edges() override { return edges_; }
    LayerId parentLayer(LayerId) const override { return LayerId(); }
    bool parentOf(ObjectId, ObjectId&) const override { return false; }
    RasterSink* raster() override { return nullptr; }
    Rect64 sceneRect() const override { return {0, 0, 0, 0}; }
    int64_t memoryCeilingBytes() const override { return int64_t(2) << 30; }

    int64_t cancelAt = 0;
    mutable int64_t asked = 0;

private:
    ObjectSource& objects_;
    const AnnotationStore& notes_;
    NoLabels labels_;
    testing_support::NullEdgeSink edges_;
    mutable CancellationSource source_;
    CancellationToken token_;
};

// Keeps the measurements asserted, by name.
class FigureSink : public AnnotationSink {
public:
    void assertLabel(ObjectId, LabelId) override { ADD_FAILURE() << "a label was asserted"; }
    void assertMeasurement(ObjectId, const char* name, double value, MeasurementUnit unit) override {
        figures[name] = {value, unit};
    }
    void flush() override {}
    int64_t assertedCount() const override { return static_cast<int64_t>(figures.size()); }

    Figures figures;
};

}  // namespace

// A workspace whose layer `a` holds the selected objects and whose layer `b` those they are
// compared with, both imported.
class ObjectOverlap : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // The two layers are siblings, as two segmentations of one slide are.
    void open(const std::vector<Shape>& aShapes, const std::vector<Shape>& bShapes,
              const std::vector<std::string>& bProperties = {}) {
        createWorkspace();
        b = import("b", workspace->layers().pixelLayer(), bShapes, bProperties);
        a = import("a", workspace->layers().pixelLayer(), aShapes);
    }
    // `b` is the parent layer of `a`, so its objects can be parents.
    void openNested(const std::vector<Shape>& aShapes, const std::vector<Shape>& bShapes) {
        createWorkspace();
        b = import("b", workspace->layers().pixelLayer(), bShapes);
        a = import("a", b, aShapes);
    }

    void createWorkspace() {
        fs::create_directories(dir.path());
        const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 0).u8string();
        workspace =
            Workspace::create((dir.path() / "ws").u8string().c_str(), slide.c_str(), 0, Configuration::defaults());
    }

    // Declares a layer and fills it from the shapes.
    LayerId import(const std::string& name, LayerId parent, const std::vector<Shape>& shapes,
                   const std::vector<std::string>& properties = {}) {
        const LayerId layer = workspace->layerLifecycle().declareSemantic(name.c_str(), parent);
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(shapes, properties));
        StageDefinition def(("import-" + name).c_str());
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, path.c_str()).importPolicy(ImportPolicy::Permissive);
        run(def);
        return layer;
    }

    StageDefinition definition(const OperationParameters& parameters) const {
        StageDefinition def("overlap");
        def.selectsObjects(ObjectQuery().layer(a)).readsLayer(b).objectRule(kOverlap, parameters);
        return def;
    }

    // The stage, depending on `classify`.
    StageDefinition classDefinition(const OperationParameters& parameters) const {
        StageDefinition def = definition(parameters);
        def.dependsOn("classify");
        return def;
    }

    // Declares and runs a classifier of `b` by area: "large" from the cut-off up, else "small".
    StageId classify(double cutoff) {
        const char* const classes[] = {"small", "large"};
        StageDefinition def("classify");
        def.selectsObjects(ObjectQuery().layer(b))
            .objectRule("object.threshold_classes", OperationParameters()
                                                        .setString("measurement", "area")
                                                        .setDoubleArray("cutoffs", &cutoff, 1)
                                                        .setStringArray("classes", classes, 2));
        return run(def);
    }

    StageId run(const OperationParameters& parameters) { return run(definition(parameters)); }
    StageId run(const StageDefinition& def) {
        const StageId id = workspace->stages().declare(def);
        StageRunner(*workspace, id).run();
        return id;
    }

    // Every measurement the stage asserted on the object of `a` with that anchor, by name.
    Figures figures(StageId stage, Point64 anchor = kOrigin) const {
        const StorePtr store = workspace->store();
        const AnnotationStore& notes = store->annotations();
        const ObjectId id = ObjectId::fromAnchor(a, anchor);
        ObjectRecord record;
        if (!store->objects().get(id, record)) {
            ADD_FAILURE() << "no object at (" << anchor.x << ", " << anchor.y << ")";
            return {};
        }
        Figures out;
        for (int32_t i = 0; i < notes.assertedMeasurementCount(id); ++i) {
            if (notes.measurementAssertedBy(id, i) != stage) continue;
            const Measurement figure = notes.assertedMeasurementAt(id, i);
            out[figure.name()] = {figure.value(), figure.unit()};
        }
        return out;
    }

    // The parent of the object of `a` at the origin; an invalid id without one.
    ObjectId parent() const {
        ObjectId found;
        return workspace->store()->edges().parentOf(ObjectId::fromAnchor(a, kOrigin), found) ? found : ObjectId();
    }

    // Runs the stage, expecting a StageError whose text holds `text`, and nothing run.
    void expectRefused(const StageDefinition& def, const std::string& text) {
        SCOPED_TRACE(text);
        const StageId id = workspace->stages().declare(def);
        try {
            StageRunner(*workspace, id).run();
            ADD_FAILURE() << "no StageError";
        } catch (const StageError& e) {
            EXPECT_STREQ(e.stageName(), "overlap");
            EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
        }
        EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId a;
    LayerId b;
};

TEST_F(ObjectOverlap, IdenticalSquares) {
    open({square()}, {square()});
    expectFigures(figures(run(overlapping())), measured(1, 1, 1, 1));
}

TEST_F(ObjectOverlap, HalfOverlappingSquares) {
    // 50 pixels in both, 150 in either.
    open({square()}, {{rectangle(5, 0, 15, 10)}});
    expectFigures(figures(run(overlapping())), measured(1, 50.0 / 150.0, 0.5, 0.5));
}

TEST_F(ObjectOverlap, ASquareInsideALargerOne) {
    open({{rectangle(2, 2, 6, 6)}}, {square()});
    expectFigures(figures(run(overlapping()), {2, 2}), measured(1, 0.16, 1, 1));
}

TEST_F(ObjectOverlap, TwoCandidatesCoverHalves) {
    open({square()}, {{rectangle(0, 0, 5, 10)}, {rectangle(5, 0, 10, 10)}});
    expectFigures(figures(run(overlapping())), measured(2, 0.5, 0.5, 1));
}

TEST_F(ObjectOverlap, TheBestOfUnequalCandidatesAndTheirUnionCount) {
    // 100 pixels against 40 (rows 0 to 3) and 60 (rows 2 to 7), which share 20: the second is the
    // better, though its id is the larger, and together they cover 80.
    open({square()}, {{rectangle(0, 0, 10, 4)}, {rectangle(0, 2, 10, 8)}});
    expectFigures(figures(run(overlapping())), measured(2, 0.6, 0.6, 0.8));
}

TEST_F(ObjectOverlap, CandidatesThatReachBeyondTheObjectOnEverySide) {
    // The object is rows 10 to 19. The first candidate has fewer rows than it and starts above it,
    // the second has more and passes it on both sides: 50 of 240 pixels and 40 of 160, which share
    // 20. The second is the better.
    open({{rectangle(10, 10, 20, 20)}}, {{rectangle(0, 7, 30, 15)}, {rectangle(12, 0, 16, 40)}});
    expectFigures(figures(run(overlapping()), {10, 10}), measured(2, 40.0 / 220.0, 0.4, 0.7));
}

TEST_F(ObjectOverlap, AHoleIsNotIntersection) {
    open({{rectangle(0, 0, 10, 10), rectangle(3, 3, 7, 7)}}, {{rectangle(3, 3, 7, 7)}});
    expectFigures(figures(run(overlapping())), zeros());
}

TEST_F(ObjectOverlap, TouchingSquaresDoNotOverlap) {
    open({square()}, {{rectangle(10, 0, 20, 10)}});
    expectFigures(figures(run(overlapping())), zeros());
}

TEST_F(ObjectOverlap, NoCandidatesGiveZeros) {
    open({square(), {rectangle(50, 50, 60, 60)}}, {});
    const StageId id = run(overlapping());
    expectFigures(figures(id), zeros());
    expectFigures(figures(id, {50, 50}), zeros());
}

TEST_F(ObjectOverlap, AZeroAreaOutlineRecordsZeros) {
    // A polygon refuses a ring on one line, so this is a sliver: at the height y it spans 0.9 y to
    // y, and no row's centre line meets a pixel's centre there but at the sliver's right side,
    // where a centre does not belong to it. The object of `b` covers it.
    open({{{{0, 0}, {10, 10}, {9, 10}}}}, {square()});
    expectFigures(figures(run(overlapping())), zeros());
}

TEST_F(ObjectOverlap, MinimumIoUGatesTheBestFigures) {
    openNested({square()}, {{rectangle(5, 0, 15, 10)}});
    const StageId id = run(overlapping().setDouble("minimumIoU", 0.5).setBool("assignParent", true));
    expectFigures(figures(id), measured(1, 0, 0, 0.5));
    EXPECT_FALSE(parent().isValid());
}

TEST_F(ObjectOverlap, AnIoUOfExactlyTheMinimumCounts) {
    openNested({square()}, {{rectangle(0, 0, 5, 10)}});
    const StageId id = run(overlapping().setDouble("minimumIoU", 0.5).setBool("assignParent", true));
    expectFigures(figures(id), measured(1, 0.5, 0.5, 0.5));
    EXPECT_EQ(parent(), ObjectId::fromAnchor(b, {0, 0}));
}

TEST_F(ObjectOverlap, AssignParentWritesTheEdgeToTheBest) {
    // Both candidates are as good, and the one with the larger id is the first of the file.
    openNested({square()}, {{rectangle(5, 0, 10, 10)}, {rectangle(0, 0, 5, 10)}});
    const StageId id = workspace->stages().declare(definition(overlapping().setBool("assignParent", true)));
    StageRunner runner(*workspace, id);
    runner.run();
    EXPECT_EQ(runner.edgesAsserted(), 1);
    expectFigures(figures(id), measured(2, 0.5, 0.5, 1));
    EXPECT_EQ(parent(), ObjectId::fromAnchor(b, {0, 0}));
}

TEST_F(ObjectOverlap, AssignParentKeepsAnExistingParent) {
    // object.relate attaches the square to the small object that holds its anchor; the best match
    // is the other one.
    openNested({square()}, {{rectangle(0, 0, 3, 3)}, {rectangle(2, 0, 12, 10)}});
    StageDefinition relate("relate");
    relate.selectsObjects(ObjectQuery().layer(a))
        .readsLayer(b)
        .objectRule("object.relate", OperationParameters().setString("regions", "b"));
    run(relate);
    ASSERT_EQ(parent(), ObjectId::fromAnchor(b, {0, 0}));

    const StageId id = workspace->stages().declare(definition(overlapping().setBool("assignParent", true)));
    StageRunner runner(*workspace, id);
    runner.run();
    EXPECT_EQ(runner.edgesAsserted(), 0);
    // 9 and 80 pixels, which share 3.
    expectFigures(figures(id), measured(2, 80.0 / 120.0, 0.8, 0.86));
    EXPECT_EQ(parent(), ObjectId::fromAnchor(b, {0, 0}));
}

TEST_F(ObjectOverlap, AnEdgeOfAnUnfinishedStageStays) {
    // The row a crashed stage leaves: parentOf() does not see it, and the store refuses a second.
    openNested({square()}, {{rectangle(0, 0, 3, 3)}, {rectangle(2, 0, 12, 10)}});
    StageDefinition def("unfinished");
    def.selectsObjects(ObjectQuery().layer(a)).readsLayer(b).objectRule(kOverlap, overlapping());
    const StageId unfinished = workspace->stages().declare(def);
    {
        const EdgeWriterPtr writer = workspace->store()->edges().writerForStage(unfinished);
        writer->assertParent(ObjectId::fromAnchor(a, kOrigin), ObjectId::fromAnchor(b, {0, 0}));
        writer->flush();
    }
    const StageId id = run(overlapping().setBool("assignParent", true));
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    EXPECT_FALSE(parent().isValid());
    EXPECT_EQ(workspace->store()->edges().parentEdgeCount(), 1);
}

TEST_F(ObjectOverlap, AssignParentDefaultsToFalse) {
    openNested({square()}, {square()});
    expectFigures(figures(run(overlapping())), measured(1, 1, 1, 1));
    EXPECT_FALSE(parent().isValid());
}

TEST_F(ObjectOverlap, PrefixNamesTheMeasurements) {
    open({square()}, {square()});
    expectFigures(figures(run(overlapping().setString("prefix", "ov"))), measured(1, 1, 1, 1, "ov"));
}

TEST_F(ObjectOverlap, OnlyTheLabelledClassCounts) {
    // The first object of `b` covers rows 0 to 7 and is large, the second rows 5 to 9 and is small.
    open({square()}, {{rectangle(0, 0, 10, 8)}, {rectangle(0, 5, 10, 10)}}, {areaOf(80), areaOf(50)});
    classify(60);
    expectFigures(figures(run(classDefinition(classOverlapping("small")))), measured(1, 0.5, 0.5, 0.5));
    expectFigures(figures(run(classDefinition(classOverlapping("large")))), measured(1, 0.8, 0.8, 0.8));
    expectFigures(figures(run(overlapping())), measured(2, 0.8, 0.8, 1));
}

TEST_F(ObjectOverlap, ALabelAloneIsTheObjectsOwn) {
    open({square()}, {{rectangle(0, 0, 10, 8)}, {rectangle(0, 5, 10, 10)}},
         {qupathClass("Tumour"), qupathClass("Stroma")});
    expectFigures(figures(run(overlapping().setString("label", "Stroma"))), measured(1, 0.5, 0.5, 0.5));
    expectFigures(figures(run(overlapping().setString("label", "No such class"))), zeros());
}

TEST_F(ObjectOverlap, Refusals) {
    const auto refused = [](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        try {
            OperationCatalog::instance().createRule(kOverlap, parameters);
            ADD_FAILURE() << "the parameters were accepted";
        } catch (const InvalidArgumentError& e) {
            EXPECT_EQ(std::string(e.what()), "object.overlap: parameter " + problem);
        }
    };
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(kOverlap, overlapping().setString("label", "large")));
    refused(OperationParameters(), "'layer' is required");
    refused(overlapping(""), "'layer' must not be empty");
    for (const double iou : {-0.1, 1.5}) {
        refused(overlapping().setDouble("minimumIoU", iou), "'minimumIoU' must be between 0 and 1");
    }
    refused(overlapping().setString("prefix", ""), "'prefix' must not be empty");
    refused(overlapping().setString("prefix", "x."), "'prefix' must not end with a dot");
    refused(overlapping().setString("labelledBy", "classify"),
            "'labelledBy' needs the class of the layer's objects, in label");
    refused(classOverlapping().setString("classMeasurement", "grade"),
            "'classMeasurement' must be \"class\" with labelledBy");

    open({square()}, {square()}, {areaOf(100)});
    classify(60);
    const std::string gate = "cannot run: object.overlap: parameter ";
    expectRefused(definition(overlapping("nowhere")),
                  gate + "'layer' names layer \"nowhere\", which the workspace does not have");
    import("loose", workspace->layers().pixelLayer(), {square()});
    expectRefused(definition(overlapping("loose")),
                  gate + "'layer' names layer \"loose\", which the stage does not declare with readsLayer");
    expectRefused(definition(overlapping("a")), gate + "'layer' is the selection's own layer");
    expectRefused(definition(classOverlapping()),
                  gate + "'labelledBy' names stage \"classify\", which the stage does not declare with dependsOn");
    expectRefused(definition(classOverlapping().setString("labelledBy", "nowhere")),
                  gate + "'labelledBy' names stage \"nowhere\", which the workspace does not have");
    expectRefused(classDefinition(classOverlapping("huge")),
                  gate + "'label' is \"huge\" but stage \"classify\" has the classes \"small\", \"large\"");
    // `b` is a sibling of `a`. RuleContext gives no name for the selection's layer, so the message
    // has its id.
    expectRefused(definition(overlapping().setBool("assignParent", true)),
                  gate + "'layer' names layer \"b\", which is no ancestor of the layer the stage selects (id " +
                      std::to_string(a.value()) +
                      "), so its objects cannot be parents; set assignParent to false for the figures alone");
}

TEST_F(ObjectOverlap, StaleWithTheOtherLayer) {
    open({square()}, {square()});
    const StageId id = run(overlapping());
    const StageRegistry& stages = workspace->stages();
    expectFigures(figures(id), measured(1, 1, 1, 1));
    EXPECT_FALSE(stages.isStale(id));

    writeFile(dir.path() / "b.geojson", collection({{rectangle(5, 0, 15, 10)}}, {}));
    StageId producer;
    ASSERT_TRUE(stages.find("import-b", producer));
    StageRunner(*workspace, producer).run();
    EXPECT_TRUE(stages.isStale(id));

    StageRunner(*workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    expectFigures(figures(id), measured(1, 50.0 / 150.0, 0.5, 0.5));
}

TEST_F(ObjectOverlap, ACancelledTokenStopsTheRun) {
    open({square()}, {square()});
    const StageId id = workspace->stages().declare(definition(overlapping()));
    CancellationSource source;
    source.cancel();
    StageRunner runner(*workspace, id);
    runner.cancellation(source.token());
    EXPECT_THROW(runner.run(), CancelledError);
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    EXPECT_TRUE(figures(id).empty());
}

TEST_F(ObjectOverlap, CancellationAmongTheCandidatesStopsTheObject) {
    open({square()}, {});
    const StorePtr store = workspace->store();
    FakeObjectSource objects(std::vector<ObjectRecord>(1000, rec(1, 5, 0, 10)));
    MemoryContext context(objects, store->annotations());
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kOverlap, overlapping());
    rule->prepare(context, ObjectQuery().layer(LayerId(2)));
    const ObjectRecord object = rec(2, 0, 0, 10);
    context.cancelAt = context.asked + 100;
    FigureSink sink;
    EXPECT_THROW(rule->apply(context.view(object), sink), CancelledError);
    EXPECT_EQ(context.asked, context.cancelAt) << "the search went on after the cancellation";
    EXPECT_TRUE(sink.figures.empty());
}

TEST_F(ObjectOverlap, ADiagonalPolygonMatchesItself) {
    const Shape triangle{{{0, 0}, {20, 0}, {0, 20}}};
    open({triangle}, {triangle});
    expectFigures(figures(run(overlapping())), measured(1, 1, 1, 1));
}

TEST_F(ObjectOverlap, TrianglesOnADiagonalDoNotOverlap) {
    open({{{{0, 0}, {20, 0}, {0, 20}}}}, {{{{20, 0}, {20, 20}, {0, 20}}}});
    expectFigures(figures(run(overlapping())), zeros());
}

TEST_F(ObjectOverlap, TheCatalogDescribesTheRule) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRule(kOverlap));
    const int32_t length = catalog.describe(kOverlap, nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describe(kOverlap, json.data(), length + 1), length);
    json.pop_back();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    EXPECT_STREQ(document["name"].GetString(), kOverlap);
    EXPECT_STREQ(document["kind"].GetString(), "objectRule");
    EXPECT_EQ(std::string(document["description"].GetString()).rfind("Compares each object with the objects of", 0), 0u)
        << json;
    EXPECT_NE(json.find("docs/algorithms/overlap.md"), std::string::npos) << json;
    const rapidjson::Value& required = document["parameters"]["required"];
    ASSERT_EQ(required.Size(), 1u) << json;
    EXPECT_STREQ(required[0].GetString(), "layer");

    const rapidjson::Value& properties = document["parameters"]["properties"];
    EXPECT_EQ(properties.MemberCount(), 7u) << json;
    const std::map<std::string, std::string> types = {
        {"layer", "string"},  {"label", "string"},      {"labelledBy", "string"},   {"classMeasurement", "string"},
        {"prefix", "string"}, {"minimumIoU", "number"}, {"assignParent", "boolean"}};
    for (const auto& [name, type] : types) {
        ASSERT_TRUE(properties.HasMember(name.c_str())) << name;
        EXPECT_EQ(properties[name.c_str()]["type"].GetString(), type) << name;
        EXPECT_EQ(properties[name.c_str()].HasMember("default"), name != "layer") << name;
    }
    // The layer is one the stage has to declare as read.
    EXPECT_NE(std::string(properties["layer"]["description"].GetString()).find("readsLayer"), std::string::npos);
    const std::map<std::string, std::string> texts = {
        {"label", ""}, {"labelledBy", ""}, {"classMeasurement", "class"}, {"prefix", "overlap"}};
    for (const auto& [name, value] : texts) {
        EXPECT_EQ(properties[name.c_str()]["default"].GetString(), value) << name;
    }
    EXPECT_EQ(properties["minimumIoU"]["default"].GetDouble(), 0.0);
    EXPECT_EQ(properties["minimumIoU"]["minimum"].GetDouble(), 0.0);
    EXPECT_EQ(properties["minimumIoU"]["maximum"].GetDouble(), 1.0);
    EXPECT_FALSE(properties["assignParent"]["default"].GetBool());
}

TEST_F(ObjectOverlap, ManyCellsAgainstOneDetailedRegion) {
    // A star of 20,000 vertices, its radius 10,000 and 9,990 by turns, so that the cells' field lies
    // just inside its left side: that is at x = 144 at most over the field, and no cell reaches below
    // x = 183. Neighbouring vertices are 3 pixels apart, so rounding them leaves the star simple.
    constexpr int kVertices = 20000;
    constexpr int64_t kCentre = 10100;
    Outline star;
    for (int k = 0; k < kVertices; ++k) {
        const double angle = 2.0 * 3.14159265358979 * k / kVertices;
        const double radius = k % 2 == 0 ? 10000.0 : 9990.0;
        star.push_back({kCentre + std::llround(radius * std::cos(angle)),
                        kCentre + std::llround(radius * std::sin(angle))});
    }
    std::vector<Shape> cells = RandomShapes().cells(2000);
    for (Shape& cell : cells) {
        for (Point64& p : cell.front()) p.y += kCentre - 1000;
    }
    open(cells, {{star}});
    const StageId id = run(overlapping());
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    EXPECT_EQ(detail::overlapCandidateScansForTesting(), 1);

    for (const Shape& cell : cells) {
        Polygon outline;
        outline.addRing(cell.front().data(), static_cast<int64_t>(cell.front().size()), false);
        const Point64 anchor = outline.anchor();
        SCOPED_TRACE("the cell at (" + std::to_string(anchor.x) + ", " + std::to_string(anchor.y) + ")");
        const Figures found = figures(id, anchor);
        ASSERT_EQ(found.size(), 4u);
        EXPECT_GT(found.at("overlap.iou").value, 0.0);
        EXPECT_EQ(found.at("overlap.count").value, 1.0);
        EXPECT_EQ(found.at("overlap.fraction").value, 1.0);
        EXPECT_EQ(found.at("overlap.covered").value, 1.0);
    }
}

TEST_F(ObjectOverlap, ALargeRegionPairNeedsNoDenseGrid) {
    // 25,000,000 pixels against 16,000,000, all of them in both.
    const Shape region{rectangle(0, 0, 5000, 5000)};
    open({region}, {{rectangle(1000, 1000, 5000, 5000)}});
    const Figures found = figures(run(overlapping()));
    ASSERT_EQ(found.size(), 4u);
    EXPECT_EQ(found.at("overlap.count").value, 1.0);
    EXPECT_EQ(found.at("overlap.iou").value, 0.64);
    EXPECT_EQ(found.at("overlap.fraction").value, 0.64);
    EXPECT_EQ(found.at("overlap.covered").value, 0.64);

    // What the rule holds of the region: one run for each row, whatever the row's width.
    Polygon outline;
    outline.addRing(region.front().data(), static_cast<int64_t>(region.front().size()), false);
    const detail::RowRuns runs = detail::membershipRuns(outline, outline.boundingBox());
    EXPECT_EQ(runs.rows.size(), 5000u);
    size_t count = 0;
    size_t rowsOfOneRun = 0;
    for (const std::vector<detail::PixelRun>& row : runs.rows) {
        count += row.size();
        rowsOfOneRun += row.size() == 1 ? 1 : 0;
    }
    EXPECT_EQ(count, 5000u);
    EXPECT_EQ(rowsOfOneRun, 5000u);
    EXPECT_EQ(detail::runsArea(runs), 25000000);
}

TEST_F(ObjectOverlap, ALargeCandidateStaysCachedAmongManySmallOnes) {
    // 16 objects of 100 x 100 tile a region. Each holds 25 small candidates as well.
    std::vector<Shape> objects;
    std::vector<Shape> candidates{{rectangle(0, 0, 400, 400)}};
    for (int64_t y = 0; y < 400; y += 100) {
        for (int64_t x = 0; x < 400; x += 100) objects.push_back({rectangle(x, y, x + 100, y + 100)});
    }
    for (int64_t y = 5; y < 400; y += 20) {
        for (int64_t x = 5; x < 400; x += 20) candidates.push_back({rectangle(x, y, x + 10, y + 10)});
    }
    open(objects, candidates);
    const StageId id = run(overlapping());
    EXPECT_EQ(detail::overlapCandidateScansForTesting(), 401) << "a candidate was scanned more than once";
    for (const Shape& object : objects) expectFigures(figures(id, object.front().front()), measured(26, 0.0625, 1, 1));
}
