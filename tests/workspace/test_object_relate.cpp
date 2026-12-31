// Requirements: UR-SPA-2, UR-RES-5, UR-STG-14
// The built-in rule object.relate run by StageRunner: each selected object is attached to the
// region of another layer that holds its anchor, and its signed distances to the nearest region
// boundary are asserted.
#include "common/temp_path.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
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
#include <limits>
#include <map>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kRelate = "object.relate";

using Outline = std::vector<Point64>;
using Shape = std::vector<Outline>;  // the outer ring, then the holes

Outline rectangle(int64_t x0, int64_t y0, int64_t x1, int64_t y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }

// The hand scene. The regions:
//   R1 (0,0)-(100,100) with the hole (40,40)-(60,60), R2 (200,0)-(300,100)
// The cells, 10 x 10 squares, each named by its top-left corner, which is its anchor:
//   A (10,10)  inside R1: 10 from its left and top sides, 20 from the hole in x and in y. Its
//              centroid (15,15) is 15 from the same sides.
//   B (45,45)  in the hole, so outside: 5 from each side of it. Its centroid (50,50) is 10 from them.
//   C (120,40) between the regions: 120 - 100 = 20 from R1, 200 - 130 = 70 from R2. Its centroid
//              (125,45) is 25 from R1.
//   D (94,10)  across R1's right side, x = 100: distance 0. Its anchor's pixel is inside, and its
//              centroid (99,15) is 1 from the side.
//   E (400,400) far from both: (100, 300) from R2's corner (300,100), so sqrt(100000), and its
//              centroid (405,405) is (105, 305) from it, so sqrt(104050). R1's corner is farther.
constexpr Point64 kR1{0, 0};
constexpr Point64 kR2{200, 0};
constexpr Point64 kA{10, 10};
constexpr Point64 kB{45, 45};
constexpr Point64 kC{120, 40};
constexpr Point64 kD{94, 10};
constexpr Point64 kE{400, 400};

Shape squareAt(Point64 at) { return {rectangle(at.x, at.y, at.x + 10, at.y + 10)}; }

std::vector<Shape> handRegions() {
    return {{rectangle(0, 0, 100, 100), rectangle(40, 40, 60, 60)}, {rectangle(200, 0, 300, 100)}};
}
std::vector<Shape> handCells() { return {squareAt(kA), squareAt(kB), squareAt(kC), squareAt(kD), squareAt(kE)}; }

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

OperationParameters relating(const char* regions = "regions") {
    return OperationParameters().setString("regions", regions);
}

struct Figure {
    double value;
    MeasurementUnit unit;
};
using Figures = std::map<std::string, Figure>;

// What an object without a boundary within reach gets.
Figures bare(double inside, const std::string& prefix = "region") {
    return {{prefix + ".inside", {inside, MeasurementUnit::Dimensionless}}};
}

// What an object with one gets where the pixel size is not known.
Figures measured(double inside, double distance, double centroidDistance, const std::string& prefix = "region") {
    Figures out = bare(inside, prefix);
    out[prefix + ".distance"] = {distance, MeasurementUnit::Pixels};
    out[prefix + ".centroidDistance"] = {centroidDistance, MeasurementUnit::Pixels};
    return out;
}

Figures handA() { return measured(1, 10, 15); }
Figures handB() { return measured(0, -5, -10); }
Figures handC() { return measured(0, -20, -25); }
Figures handD() { return measured(1, 0, 1); }
Figures handE() { return measured(0, -std::sqrt(100000.0), -std::sqrt(104050.0)); }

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

// A workspace whose layer `regions` lies above its layer `cells`, both imported.
class ObjectRelate : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // `pixelSize` above 0 is the workspace's pixel size in micrometres.
    void open(const std::vector<Shape>& regionShapes, const std::vector<Shape>& cellShapes, double pixelSize = 0.0) {
        fs::create_directories(dir.path());
        const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 0).u8string();
        const std::string path = (dir.path() / "ws").u8string();
        workspace = pixelSize > 0.0
                        ? Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults(), pixelSize)
                        : Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults());
        regions = import("regions", workspace->layers().pixelLayer(), regionShapes);
        cells = import("cells", regions, cellShapes);
    }
    void openHandScene(double pixelSize = 0.0) { open(handRegions(), handCells(), pixelSize); }

    // Declares a layer and fills it from the shapes.
    LayerId import(const std::string& name, LayerId parent, const std::vector<Shape>& shapes) {
        const LayerId layer = workspace->layerLifecycle().declareSemantic(name.c_str(), parent);
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(shapes));
        StageDefinition def(("import-" + name).c_str());
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, path.c_str());
        StageRunner(*workspace, workspace->stages().declare(def)).run();
        return layer;
    }

    StageDefinition definition(const OperationParameters& parameters, const char* stage = "relate") const {
        StageDefinition def(stage);
        def.selectsObjects(ObjectQuery().layer(cells)).readsLayer(regions).objectRule(kRelate, parameters);
        return def;
    }

    StageId run(const OperationParameters& parameters) { return run(definition(parameters)); }
    StageId run(const StageDefinition& def) {
        const StageId id = workspace->stages().declare(def);
        StageRunner(*workspace, id).run();
        return id;
    }

    ObjectId cell(Point64 anchor) const { return ObjectId::fromAnchor(cells, anchor); }
    ObjectId region(Point64 anchor) const { return ObjectId::fromAnchor(regions, anchor); }

    // Every measurement the stage asserted on the cell with that anchor, by name.
    Figures figures(StageId stage, Point64 anchor) const {
        const StorePtr store = workspace->store();
        const AnnotationStore& notes = store->annotations();
        const ObjectId id = cell(anchor);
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

    void expectParent(Point64 child, Point64 parent) const {
        ObjectId found;
        EXPECT_TRUE(workspace->store()->edges().parentOf(cell(child), found)) << child.x << ", " << child.y;
        EXPECT_EQ(found, region(parent)) << child.x << ", " << child.y;
    }
    void expectNoParent(Point64 child) const {
        ObjectId found;
        EXPECT_FALSE(workspace->store()->edges().parentOf(cell(child), found)) << child.x << ", " << child.y;
    }

    // Runs the stage, expecting a StageError whose text holds `text`, and nothing run.
    void expectRefused(const StageDefinition& def, const std::string& text) {
        SCOPED_TRACE(text);
        const StageId id = workspace->stages().declare(def);
        try {
            StageRunner(*workspace, id).run();
            ADD_FAILURE() << "no StageError";
        } catch (const StageError& e) {
            EXPECT_STREQ(e.stageName(), "relate");
            EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
        }
        EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId regions;
    LayerId cells;
};

TEST_F(ObjectRelate, CountsAndDistancesByHand) {
    openHandScene();
    const StageId id = workspace->stages().declare(definition(relating()));
    StageRunner runner(*workspace, id);
    runner.run();
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsAnnotated(), 5);
    EXPECT_EQ(runner.edgesAsserted(), 2);
    expectFigures(figures(id, kA), handA(), "A");
    expectFigures(figures(id, kB), handB(), "B");
    expectFigures(figures(id, kC), handC(), "C");
    expectFigures(figures(id, kD), handD(), "D");
    expectFigures(figures(id, kE), handE(), "E");
    expectParent(kA, kR1);
    expectParent(kD, kR1);
    for (const Point64 at : {kB, kC, kE}) expectNoParent(at);
}

TEST_F(ObjectRelate, TheAnchorsSideGivesTheSign) {
    // Across R2's left side, x = 200, with the anchor outside: 0, not -0. The centroid (203,15) is
    // 3 inside the region and still has the anchor's sign.
    constexpr Point64 kAcross{198, 10};
    open(handRegions(), {squareAt(kAcross)});
    const Figures found = figures(run(relating()), kAcross);
    expectFigures(found, measured(0, 0, -3), "the cell");
    EXPECT_FALSE(std::signbit(found.at("region.distance").value));
    expectNoParent(kAcross);
}

TEST_F(ObjectRelate, TheFirstRegionTheSearchMeetsNeedNotBeTheNearest) {
    // A triangle whose box, (12,12)-(112,112), is (2, 2) from the cell's corner (10,10), and whose
    // long side lies on x + y = 124, (124 - 20) / sqrt(2), about 73.5, from that corner. The square
    // is 40 - 10 = 30 below the cell, and 40 - 5 = 35 from its centroid.
    constexpr Point64 kCell{0, 0};
    open({{{{12, 112}, {112, 12}, {112, 112}}}, {rectangle(0, 40, 10, 50)}}, {squareAt(kCell)});
    expectFigures(figures(run(relating()), kCell), measured(0, -30, -35), "the cell");
}

TEST_F(ObjectRelate, ARegionBeyondTheWidestSearchIsFound) {
    // 80000 - 10 = 79990 is beyond the 65536 up to which the search widens; the centroid is at 5.
    constexpr Point64 kCell{0, 0};
    open({{rectangle(80000, 0, 80010, 10)}}, {squareAt(kCell)});
    const StageId id = run(relating());
    expectFigures(figures(id, kCell), measured(0, -79990, -79995), "the cell");
    run(relating().setDouble("maximumDistancePx", 79989.0));
    expectFigures(figures(id, kCell), bare(0), "the cell, capped");
    run(relating().setDouble("maximumDistancePx", 1e300));
    expectFigures(figures(id, kCell), measured(0, -79990, -79995), "the cell, a cap beyond any coordinate");
}

TEST_F(ObjectRelate, OfOverlappingRegionsTheSmallestIdHolds) {
    // Both hold the cell; it is 10 from the sides of the first and 5 from those of the second.
    constexpr Point64 kFirst{0, 0};
    constexpr Point64 kSecond{5, 5};
    open({{rectangle(0, 0, 50, 50)}, {rectangle(5, 5, 60, 60)}}, {squareAt(kA)});
    ASSERT_LT(region(kFirst), region(kSecond));
    expectFigures(figures(run(relating()), kA), measured(1, 10, 15), "the cell");
    expectParent(kA, kFirst);
}

TEST_F(ObjectRelate, TheCapDropsFarDistancesOnBothSides) {
    openHandScene();
    const auto capped = [](double px) { return relating().setDouble("maximumDistancePx", px); };
    StageId id = run(capped(50));
    expectFigures(figures(id, kA), handA(), "A at 50");
    expectFigures(figures(id, kB), handB(), "B at 50");
    expectFigures(figures(id, kC), handC(), "C at 50");
    expectFigures(figures(id, kD), handD(), "D at 50");
    expectFigures(figures(id, kE), bare(0), "E at 50");

    // C is exactly at 20, which lies between two steps of the search, 16 and 32.
    id = run(capped(20));
    expectFigures(figures(id, kC), handC(), "C at 20");
    id = run(capped(19.5));
    expectFigures(figures(id, kC), bare(0), "C at 19.5");

    // A is exactly at 10. The outline's distance decides for both figures: the centroid's 15 stays.
    id = run(capped(10));
    expectFigures(figures(id, kA), handA(), "A at 10");
    expectFigures(figures(id, kB), handB(), "B at 10");
    expectFigures(figures(id, kC), bare(0), "C at 10");
    // Inside beyond the cap: no distance, and the parent all the same.
    id = run(capped(9.5));
    expectFigures(figures(id, kA), bare(1), "A at 9.5");
    expectFigures(figures(id, kD), handD(), "D at 9.5");
    expectParent(kA, kR1);
    // Below the first step of the search only what touches is left.
    id = run(capped(0.5));
    expectFigures(figures(id, kB), bare(0), "B at 0.5");
    expectFigures(figures(id, kD), handD(), "D at 0.5");
}

TEST_F(ObjectRelate, AssignParentFalseWritesNoEdge) {
    openHandScene();
    const StageId id = run(relating().setBool("assignParent", false));
    expectFigures(figures(id, kA), handA(), "A");
    expectFigures(figures(id, kB), handB(), "B");
    expectFigures(figures(id, kC), handC(), "C");
    expectFigures(figures(id, kD), handD(), "D");
    expectFigures(figures(id, kE), handE(), "E");
    for (const Point64 at : {kA, kB, kC, kD, kE}) expectNoParent(at);
    EXPECT_EQ(workspace->store()->edges().parentEdgeCount(), 0);
}

TEST_F(ObjectRelate, AParentOfACompleteStageStays) {
    openHandScene();
    run(definition(relating(), "first"));
    const StageId id = workspace->stages().declare(definition(relating()));
    StageRunner runner(*workspace, id);
    runner.run();
    EXPECT_EQ(runner.edgesAsserted(), 0);
    expectFigures(figures(id, kA), handA(), "A");
    expectFigures(figures(id, kD), handD(), "D");
    expectParent(kA, kR1);
    expectParent(kD, kR1);
    EXPECT_EQ(workspace->store()->edges().parentEdgeCount(), 2);
}

TEST_F(ObjectRelate, AnEdgeOfAnUnfinishedStageStaysAndCostsNoOtherEdge) {
    // The row a crashed stage leaves: parentOf() does not see it, and the store refuses a second
    // one for the child, with every edge of the same batch.
    openHandScene();
    const StageId unfinished = workspace->stages().declare(definition(relating(), "unfinished"));
    {
        const EdgeWriterPtr writer = workspace->store()->edges().writerForStage(unfinished);
        writer->assertParent(cell(kA), region(kR2));
        writer->flush();
    }
    expectNoParent(kA);

    const StageId id = run(relating());
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    expectFigures(figures(id, kA), handA(), "A");
    expectFigures(figures(id, kD), handD(), "D");
    expectNoParent(kA);
    expectParent(kD, kR1);
    EXPECT_EQ(workspace->store()->edges().parentEdgeCount(), 2);
}

TEST_F(ObjectRelate, AnEmptyRegionsLayerGivesOutsideEverywhere) {
    open({}, handCells());
    const StageId id = run(relating());
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    for (const Point64 at : {kA, kB, kC, kD, kE}) {
        expectFigures(figures(id, at), bare(0), "a cell");
        expectNoParent(at);
    }
}

TEST_F(ObjectRelate, MicrometreTwinsWhenThePixelSizeIsKnown) {
    // Half a micrometre a pixel: A's 10 px and 15 px are 5 um and 7.5 um, C's -20 and -25 are -10
    // and -12.5. CountsAndDistancesByHand shows that there are none without a pixel size.
    openHandScene(0.5);
    StageId id = run(relating());
    Figures a = handA();
    a["region.distance.um"] = {5, MeasurementUnit::Micrometres};
    a["region.centroidDistance.um"] = {7.5, MeasurementUnit::Micrometres};
    expectFigures(figures(id, kA), a, "A");
    Figures c = handC();
    c["region.distance.um"] = {-10, MeasurementUnit::Micrometres};
    c["region.centroidDistance.um"] = {-12.5, MeasurementUnit::Micrometres};
    expectFigures(figures(id, kC), c, "C");
    // The cap is in pixels.
    id = run(relating().setDouble("maximumDistancePx", 15));
    expectFigures(figures(id, kC), bare(0), "C at 15");
}

TEST_F(ObjectRelate, PrefixNamesTheMeasurements) {
    openHandScene();
    const StageId id = run(relating().setString("prefix", "tumour.edge").setDouble("maximumDistancePx", 50));
    expectFigures(figures(id, kA), measured(1, 10, 15, "tumour.edge"), "A");
    expectFigures(figures(id, kE), bare(0, "tumour.edge"), "E");
}

TEST_F(ObjectRelate, Refusals) {
    const auto refused = [](const OperationParameters& parameters, const std::string& problem) {
        SCOPED_TRACE(problem);
        try {
            OperationCatalog::instance().createRule(kRelate, parameters);
            ADD_FAILURE() << "the parameters were accepted";
        } catch (const InvalidArgumentError& e) {
            EXPECT_EQ(std::string(e.what()), "object.relate: parameter " + problem);
        }
    };
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(kRelate, relating()));
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(kRelate, relating().setString("label", "Tumour")));
    EXPECT_NO_THROW(OperationCatalog::instance().createRule(
        kRelate, relating().setString("label", "large").setString("labelledBy", "classify")));
    refused(OperationParameters(), "'regions' is required");
    refused(relating(""), "'regions' must not be empty");
    for (const double px : {0.0, -1.0}) {
        refused(relating().setDouble("maximumDistancePx", px), "'maximumDistancePx' must be finite and above 0");
    }
    // The bag refuses a number that is not finite before the rule sees it.
    EXPECT_THROW(relating().setDouble("maximumDistancePx", std::numeric_limits<double>::quiet_NaN()),
                 InvalidArgumentError);
    refused(relating().setString("prefix", ""), "'prefix' must not be empty");
    refused(relating().setString("prefix", "x."), "'prefix' must not end with a dot");
    refused(relating().setString("labelledBy", "classify"), "'labelledBy' needs the class of the regions, in label");
    refused(relating()
                .setString("label", "large")
                .setString("labelledBy", "classify")
                .setString("classMeasurement", "grade"),
            "'classMeasurement' must be \"class\" with labelledBy");

    openHandScene();
    const std::string gate = "cannot run: object.relate: parameter ";
    expectRefused(definition(relating("nowhere")),
                  gate + "'regions' names layer \"nowhere\", which the workspace does not have");
    const LayerId loose = import("loose", workspace->layers().pixelLayer(), {{rectangle(0, 0, 100, 100)}});
    expectRefused(definition(relating("loose")),
                  gate + "'regions' names layer \"loose\", which the stage does not declare with readsLayer");
    expectRefused(definition(relating("cells")), gate + "'regions' names layer \"cells\", which is the layer the stage selects");

    // A sibling of the cells' branch. RuleContext gives no name for the selection's layer, so the
    // message has its id.
    StageDefinition sibling = definition(relating("loose"));
    sibling.readsLayer(loose);
    expectRefused(sibling, gate + "'regions' names layer \"loose\", which is no ancestor of the layer the stage selects (id " +
                               std::to_string(cells.value()) +
                               "), so its objects cannot be parents; set assignParent to false for the distances alone");
    StageDefinition distances = definition(relating("loose").setBool("assignParent", false));
    distances.readsLayer(loose);
    expectFigures(figures(run(distances), kA), handA(), "A in the sibling layer");
}

TEST_F(ObjectRelate, ARegionLayerFurtherUpCanBeTheParent) {
    openHandScene();
    const LayerId nuclei = import("nuclei", cells, {{rectangle(12, 12, 16, 16)}});
    StageDefinition def("relate");
    def.selectsObjects(ObjectQuery().layer(nuclei)).readsLayer(regions).objectRule(kRelate, relating());
    run(def);
    ObjectId parent;
    EXPECT_TRUE(workspace->store()->edges().parentOf(ObjectId::fromAnchor(nuclei, {12, 12}), parent));
    EXPECT_EQ(parent, region(kR1));
}

TEST_F(ObjectRelate, TheCatalogDescribesTheRule) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRule(kRelate));
    const int32_t length = catalog.describe(kRelate, nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describe(kRelate, json.data(), length + 1), length);
    json.pop_back();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    EXPECT_STREQ(document["kind"].GetString(), "objectRule");
    EXPECT_NE(json.find("docs/algorithms/relate.md"), std::string::npos) << json;
    const rapidjson::Value& properties = document["parameters"]["properties"];
    EXPECT_EQ(properties.MemberCount(), 7u) << json;
    const std::map<std::string, std::string> texts = {
        {"label", ""}, {"labelledBy", ""}, {"classMeasurement", "class"}, {"prefix", "region"}};
    for (const auto& [name, value] : texts) {
        ASSERT_TRUE(properties.HasMember(name.c_str())) << name;
        ASSERT_TRUE(properties[name.c_str()].HasMember("default")) << name;
        EXPECT_EQ(properties[name.c_str()]["default"].GetString(), value) << name;
    }
    ASSERT_TRUE(properties.HasMember("assignParent"));
    ASSERT_TRUE(properties["assignParent"].HasMember("default"));
    EXPECT_TRUE(properties["assignParent"]["default"].GetBool());
    for (const char* name : {"regions", "maximumDistancePx"}) {
        ASSERT_TRUE(properties.HasMember(name)) << name;
        EXPECT_FALSE(properties[name].HasMember("default")) << name;
    }
}

TEST_F(ObjectRelate, ACancelledTokenStopsTheRun) {
    openHandScene();
    const StageId id = workspace->stages().declare(definition(relating()));
    CancellationSource source;
    source.cancel();
    StageRunner runner(*workspace, id);
    runner.cancellation(source.token());
    EXPECT_THROW(runner.run(), CancelledError);
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    for (const Point64 at : {kA, kB, kC, kD, kE}) {
        EXPECT_TRUE(figures(id, at).empty());
        expectNoParent(at);
    }
}
