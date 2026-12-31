// Requirements: UR-STG-14
// The built-in rule object.neighbours run by StageRunner: the objects of a layer within a radius of
// each selected object, edge to edge, are counted, and the nearest one's distances are asserted.
#include "common/temp_path.hpp"
#include "pipeline/test_support/test_rules.hpp"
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
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kNeighbours = "object.neighbours";

using Outline = std::vector<Point64>;

Outline rectangle(int64_t x0, int64_t y0, int64_t x1, int64_t y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }

// The hand scene, 10 x 10 squares, each named by its top-left corner, which is its anchor:
//   A (0,0)-(10,10), B (13,0)-(23,10), C (10,20)-(20,30), D (30,0)-(40,10), E (200,200)-(210,210)
// Gaps in x and y, and the edge distance:
//   A-B  3,  0 -> 3        A-C  0, 10 -> 10       A-D 20, 0 -> 20
//   B-C  0, 10 -> 10       B-D  7,  0 -> 7        C-D 10, 10 -> sqrt(200), about 14.1
//   E is more than 230 from each.
// Centroids: A (5,5), B (18,5), C (15,25), D (35,5), E (205,205).
constexpr Point64 kA{0, 0};
constexpr Point64 kB{13, 0};
constexpr Point64 kC{10, 20};
constexpr Point64 kD{30, 0};
constexpr Point64 kE{200, 200};

Outline squareAt(Point64 at) { return rectangle(at.x, at.y, at.x + 10, at.y + 10); }

std::vector<Outline> handScene() { return {squareAt(kA), squareAt(kB), squareAt(kC), squareAt(kD), squareAt(kE)}; }

std::string collection(const std::vector<Outline>& outlines) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < outlines.size(); ++i) {
        if (i > 0) out += ",";
        out += R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[)";
        for (const Point64& p : outlines[i]) out += "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "],";
        const Point64& first = outlines[i].front();
        out += "[" + std::to_string(first.x) + "," + std::to_string(first.y) + R"(]]]},"properties":{}})";
    }
    return out + "]}";
}

OperationParameters radius(double px) { return OperationParameters().setDouble("radiusPx", px); }

struct Figure {
    double value;
    MeasurementUnit unit;
};
using Figures = std::map<std::string, Figure>;

// What an object without a neighbour gets.
Figures alone(const std::string& prefix = "neighbours") {
    return {{prefix + ".count", {0, MeasurementUnit::Dimensionless}},
            {prefix + ".touching", {0, MeasurementUnit::Dimensionless}}};
}

// What an object with neighbours gets where the pixel size is not known.
Figures found(double count, double touching, double distance, double centroidDistance,
             const std::string& prefix = "neighbours") {
    return {{prefix + ".count", {count, MeasurementUnit::Dimensionless}},
            {prefix + ".touching", {touching, MeasurementUnit::Dimensionless}},
            {prefix + ".distance", {distance, MeasurementUnit::Pixels}},
            {prefix + ".centroidDistance", {centroidDistance, MeasurementUnit::Pixels}}};
}

// The same names and units, and the values as EXPECT_DOUBLE_EQ compares them.
void expectFigures(const Figures& actual, const Figures& expected, const char* object) {
    SCOPED_TRACE(object);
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

// A workspace on a slide without a pixel size; open() gives it the layer `cells`, imported.
class ObjectNeighbours : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // `pixelSize` above 0 is the workspace's pixel size in micrometres.
    void open(const std::vector<Outline>& outlines, double pixelSize = 0.0) {
        fs::create_directories(dir.path());
        const std::string slide =
            testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 0).u8string();
        const std::string path = (dir.path() / "ws").u8string();
        workspace = pixelSize > 0.0
                        ? Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults(), pixelSize)
                        : Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults());
        cells = import("cells", outlines);
    }

    // Declares a layer and fills it from the outlines.
    LayerId import(const std::string& name, const std::vector<Outline>& outlines) {
        const LayerId layer =
            workspace->layerLifecycle().declareSemantic(name.c_str(), workspace->layers().pixelLayer());
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(outlines));
        StageDefinition def(("import-" + name).c_str());
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, path.c_str());
        StageRunner(*workspace, workspace->stages().declare(def)).run();
        return layer;
    }

    StageDefinition definition(const OperationParameters& parameters) const {
        StageDefinition def("neighbours");
        def.selectsObjects(ObjectQuery().layer(cells)).objectRule(kNeighbours, parameters);
        return def;
    }

    // Declares and runs the stage over the cells.
    StageId run(const OperationParameters& parameters) { return run(definition(parameters)); }
    StageId run(const StageDefinition& def) {
        const StageId id = workspace->stages().declare(def);
        StageRunner(*workspace, id).run();
        return id;
    }

    // Every measurement the stage asserted on the cell with that anchor, by name.
    Figures figures(StageId stage, Point64 anchor) const {
        const StorePtr store = workspace->store();
        const AnnotationStore& notes = store->annotations();
        const ObjectId id = ObjectId::fromAnchor(cells, anchor);
        ObjectRecord record;
        if (!store->objects().get(id, record)) {
            ADD_FAILURE() << "no cell at (" << anchor.x << ", " << anchor.y << ")";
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

    // Runs the stage, expecting a StageError whose text holds `text`, and nothing run.
    void expectRefused(const StageDefinition& def, const std::string& text) {
        SCOPED_TRACE(text);
        const StageId id = workspace->stages().declare(def);
        try {
            StageRunner(*workspace, id).run();
            ADD_FAILURE() << "no StageError";
        } catch (const StageError& e) {
            EXPECT_STREQ(e.stageName(), "neighbours");
            EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
        }
        EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId cells;
};

TEST_F(ObjectNeighbours, CountsAndDistancesByHand) {
    open(handScene());

    // A-B is exactly at the radius and counts; every other pair is beyond it. The centroids of A
    // and B are 18 - 5 = 13 apart.
    StageId id = run(radius(3));
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    expectFigures(figures(id, kA), found(1, 0, 3, 13), "A at 3");
    expectFigures(figures(id, kB), found(1, 0, 3, 13), "B at 3");
    expectFigures(figures(id, kC), alone(), "C at 3");
    expectFigures(figures(id, kD), alone(), "D at 3");
    expectFigures(figures(id, kE), alone(), "E at 3");

    // A: B at 3 and C at 10. B: A at 3, D at 7 and C at 10. D: B at 7, centroids 35 - 18 = 17 apart;
    // C is 10 away in x and in y, so its box meets D's grown box, but sqrt(200) away.
    // C: A and B, both at 10. A has the smaller id, and its centroid is (10, 20) from C's:
    // sqrt(100 + 400). B's would be (3, 20) away.
    id = run(radius(10));
    expectFigures(figures(id, kA), found(2, 0, 3, 13), "A at 10");
    expectFigures(figures(id, kB), found(3, 0, 3, 13), "B at 10");
    expectFigures(figures(id, kC), found(2, 0, 10, std::sqrt(500.0)), "C at 10");
    expectFigures(figures(id, kD), found(1, 0, 7, 17), "D at 10");
    expectFigures(figures(id, kE), alone(), "E at 10");
}

TEST_F(ObjectNeighbours, AFractionalRadiusIsNotRounded) {
    open(handScene());
    // A-B is 3 and B-D is 7.
    StageId id = run(radius(2.9));
    for (const Point64 at : {kA, kB, kC, kD, kE}) expectFigures(figures(id, at), alone(), "at 2.9");
    id = run(radius(6.9));
    expectFigures(figures(id, kB), found(1, 0, 3, 13), "B at 6.9");
    expectFigures(figures(id, kD), alone(), "D at 6.9");
}

TEST_F(ObjectNeighbours, ARadiusBeyondAnyCoordinateFindsEveryObject) {
    open(handScene());
    const StageId id = run(radius(1e300));
    // The other four of the scene; the nearest are those of the hand figures. E's nearest is C:
    // (180, 170) away corner to corner, against (177, 190) for B, (160, 190) for D and (190, 190)
    // for A. 180^2 + 170^2 = 61300 and 160^2 + 190^2 = 61700. The centroids of C and E are
    // (190, 180) apart: 36100 + 32400 = 68500.
    expectFigures(figures(id, kA), found(4, 0, 3, 13), "A");
    expectFigures(figures(id, kD), found(4, 0, 7, 17), "D");
    expectFigures(figures(id, kE), found(4, 0, std::sqrt(61300.0), std::sqrt(68500.0)), "E");
}

TEST_F(ObjectNeighbours, TouchingAlongAnEdgeIsCountedAtDistanceZero) {
    // F (10,0)-(20,10) shares A's right edge; G (20,10)-(30,20) shares only a corner with F and is
    // 10 from A in x. Centroids: A (5,5), F (15,5), G (25,15).
    constexpr Point64 kF{10, 0};
    constexpr Point64 kG{20, 10};
    open({squareAt(kA), squareAt(kF), squareAt(kG)});
    const StageId id = run(radius(1));
    expectFigures(figures(id, kA), found(1, 1, 0, 10), "A");
    // F touches both; A has the smaller id.
    expectFigures(figures(id, kF), found(2, 2, 0, 10), "F");
    // F's centroid is (10, 10) from G's.
    expectFigures(figures(id, kG), found(1, 1, 0, std::sqrt(200.0)), "G");
}

TEST_F(ObjectNeighbours, NeverCountsItself) {
    // A and E alone: with every object in reach each has one neighbour, the other, and touches
    // nothing. Corner to corner (190, 190), centroids (200, 200).
    open({squareAt(kA), squareAt(kE)});
    const Figures other = found(1, 0, std::sqrt(72200.0), std::sqrt(80000.0));
    StageId id = run(radius(500));
    expectFigures(figures(id, kA), other, "A");
    expectFigures(figures(id, kE), other, "E");
    id = run(radius(10));
    expectFigures(figures(id, kA), alone(), "A alone");
    expectFigures(figures(id, kE), alone(), "E alone");
}

TEST_F(ObjectNeighbours, DistancesAbsentWithoutANeighbour) {
    open(handScene(), 0.5);
    const Figures e = figures(run(radius(10)), kE);
    for (const char* name : {"neighbours.distance", "neighbours.centroidDistance", "neighbours.distance.um",
                             "neighbours.centroidDistance.um"}) {
        EXPECT_EQ(e.count(name), 0u) << name;
    }
    expectFigures(e, alone(), "E");
}

TEST_F(ObjectNeighbours, BoxWithinRadiusButOutlineBeyondIsNotCounted) {
    // A thin diagonal bar. Its box, (13,3)-(30,20), is 3 from A's. Its long side on A's side runs
    // from (13,19) to (29,3), on x + y = 32; A's corner (10,10) has x + y = 20 and projects to
    // (16,16), inside that side, so the distance is 12 / sqrt(2) = sqrt(72), about 8.49.
    // The bar's centroid is the mean of its corners, (21.5, 11.5): (16.5, 6.5) from A's.
    constexpr Point64 kBar{29, 3};
    open({squareAt(kA), {{13, 19}, {14, 20}, {30, 4}, {29, 3}}});
    StageId id = run(radius(5));
    expectFigures(figures(id, kA), alone(), "A at 5");
    expectFigures(figures(id, kBar), alone(), "the bar at 5");

    const Figures expected = found(1, 0, std::sqrt(72.0), std::sqrt(16.5 * 16.5 + 6.5 * 6.5));
    id = run(radius(10));
    expectFigures(figures(id, kA), expected, "A at 10");
    expectFigures(figures(id, kBar), expected, "the bar at 10");
}

TEST_F(ObjectNeighbours, MicrometreTwinsWhenThePixelSizeIsKnown) {
    // Half a micrometre a pixel: 3 px is 1.5 um and 13 px is 6.5 um. The radius stays in pixels.
    open(handScene(), 0.5);
    const StageId id = run(radius(3));
    Figures expected = found(1, 0, 3, 13);
    expected["neighbours.distance.um"] = {1.5, MeasurementUnit::Micrometres};
    expected["neighbours.centroidDistance.um"] = {6.5, MeasurementUnit::Micrometres};
    expectFigures(figures(id, kA), expected, "A");
    expectFigures(figures(id, kC), alone(), "C");
}

TEST_F(ObjectNeighbours, AnotherLayerAsThePool) {
    open({squareAt(kA), squareAt(kB), squareAt(kE)});
    // One nucleus inside A, and one inside E with E's own anchor, which is another object.
    const LayerId nuclei = import("nuclei", {rectangle(3, 3, 6, 6), rectangle(200, 200, 204, 204)});
    StageDefinition def = definition(radius(5).setString("layer", "nuclei"));
    def.readsLayer(nuclei);
    const StageId id = run(def);
    // Centroids: A (5,5) and its nucleus (4.5,4.5); E (205,205) and its nucleus (202,202).
    expectFigures(figures(id, kA), found(1, 1, 0, std::sqrt(0.5)), "A");
    expectFigures(figures(id, kE), found(1, 1, 0, std::sqrt(18.0)), "E");
    // A's nucleus is 13 - 6 = 7 away. A itself, 3 away, is not in the pool.
    expectFigures(figures(id, kB), alone(), "B");
}

TEST_F(ObjectNeighbours, PrefixNamesTheMeasurements) {
    open(handScene());
    const StageId id = run(radius(3).setString("prefix", "near"));
    expectFigures(figures(id, kA), found(1, 0, 3, 13, "near"), "A");
    expectFigures(figures(id, kE), alone("near"), "E");
}

TEST_F(ObjectNeighbours, AnUndeclaredOrUnknownLayerIsRefusedAtTheGate) {
    open(handScene());
    import("nuclei", {rectangle(3, 3, 6, 6)});
    expectRefused(definition(radius(5).setString("layer", "nuclei")),
                  "cannot run: object.neighbours: parameter 'layer' names layer \"nuclei\", which the stage does not "
                  "declare with readsLayer");
    expectRefused(definition(radius(5).setString("layer", "nowhere")),
                  "cannot run: object.neighbours: parameter 'layer' names layer \"nowhere\", which the workspace does "
                  "not have");
}

TEST_F(ObjectNeighbours, CreateRefusals) {
    const auto refused = [](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        try {
            OperationCatalog::instance().createRule(kNeighbours, parameters);
            ADD_FAILURE() << "the parameters were accepted";
        } catch (const InvalidArgumentError& e) {
            EXPECT_EQ(std::string(e.what()), "object.neighbours: parameter " + problem);
        }
    };
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(kNeighbours, radius(5)));
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(
        kNeighbours, radius(5).setString("label", "positive").setString("labelledBy", "classify")));
    refused(OperationParameters(), "'radiusPx' is required");
    for (const double px : {0.0, -1.0}) refused(radius(px), "'radiusPx' must be finite and above 0");
    // The bag refuses a number that is not finite before the rule sees it.
    EXPECT_THROW(radius(std::numeric_limits<double>::quiet_NaN()), InvalidArgumentError);
    EXPECT_THROW(radius(std::numeric_limits<double>::infinity()), InvalidArgumentError);
    refused(radius(5).setString("label", "positive"), "'label' needs the stage that asserted it, in labelledBy");
    refused(radius(5).setString("labelledBy", "classify"), "'labelledBy' needs the class to count, in label");
    refused(radius(5).setString("classMeasurement", ""), "'classMeasurement' must not be empty");
    refused(radius(5).setString("prefix", ""), "'prefix' must not be empty");
    refused(radius(5).setString("prefix", "x."), "'prefix' must not end with a dot");
}

TEST_F(ObjectNeighbours, TheCatalogDescribesTheRule) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRule(kNeighbours));
    const int32_t length = catalog.describe(kNeighbours, nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describe(kNeighbours, json.data(), length + 1), length);
    json.pop_back();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    EXPECT_STREQ(document["kind"].GetString(), "objectRule");
    EXPECT_NE(json.find("docs/algorithms/neighbours.md"), std::string::npos) << json;
    const rapidjson::Value& properties = document["parameters"]["properties"];
    EXPECT_EQ(properties.MemberCount(), 6u) << json;
    for (const char* name : {"radiusPx", "layer", "label", "labelledBy", "classMeasurement", "prefix"}) {
        EXPECT_TRUE(properties.HasMember(name)) << name;
    }
}
