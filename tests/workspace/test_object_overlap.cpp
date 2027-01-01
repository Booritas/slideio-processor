// Requirements: UR-SPA-4, UR-STG-14
// The built-in rule object.overlap run by StageRunner: each selected object is compared with the
// objects of another layer, and how many overlap it, the intersection over union with the best of
// them, that one's share of the object and the share of the object that all of them cover are
// asserted.
#include "common/temp_path.hpp"
#include "workspace/support/random_shapes.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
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

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::Outline;
using testing_support::rectangle;
using testing_support::Shape;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kOverlap = "object.overlap";

// The selected object of most tests: 10 x 10 pixels, its anchor at the origin.
constexpr Point64 kOrigin{0, 0};
Shape square() { return {rectangle(0, 0, 10, 10)}; }

std::string collection(const std::vector<Shape>& shapes) {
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
        out += R"(]},"properties":{}})";
    }
    return out + "]}";
}

OperationParameters overlapping(const char* layer = "b") { return OperationParameters().setString("layer", layer); }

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

}  // namespace

// A workspace whose layer `a` holds the selected objects and whose layer `b` those they are
// compared with, both imported.
class ObjectOverlap : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // The two layers are siblings, as two segmentations of one slide are.
    void open(const std::vector<Shape>& aShapes, const std::vector<Shape>& bShapes) {
        createWorkspace();
        b = import("b", workspace->layers().pixelLayer(), bShapes);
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
    LayerId import(const std::string& name, LayerId parent, const std::vector<Shape>& shapes) {
        const LayerId layer = workspace->layerLifecycle().declareSemantic(name.c_str(), parent);
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(shapes));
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

TEST_F(ObjectOverlap, RefusesItsOwnLayerAndBadValues) {
    const auto refused = [](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        try {
            OperationCatalog::instance().createRule(kOverlap, parameters);
            ADD_FAILURE() << "the parameters were accepted";
        } catch (const InvalidArgumentError& e) {
            EXPECT_EQ(std::string(e.what()), "object.overlap: parameter " + problem);
        }
    };
    refused(OperationParameters(), "'layer' is required");
    for (const double iou : {-0.1, 1.5}) {
        refused(overlapping().setDouble("minimumIoU", iou), "'minimumIoU' must be between 0 and 1");
    }
    refused(overlapping().setString("prefix", ""), "'prefix' must not be empty");
    refused(overlapping().setString("prefix", "x."), "'prefix' must not end with a dot");

    open({square()}, {square()});
    expectRefused(definition(overlapping("a")), "object.overlap: parameter 'layer' is the selection's own layer");
}
