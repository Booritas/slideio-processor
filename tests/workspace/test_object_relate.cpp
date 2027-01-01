// Requirements: UR-SPA-2, UR-RES-5, UR-STG-14
// The built-in rule object.relate run by StageRunner: each selected object is attached to the
// region of another layer that holds its anchor, and its signed distances to the nearest region
// boundary are asserted.
#include "common/temp_path.hpp"
#include "core/fake_object_source.hpp"
#include "pipeline/test_support/test_rules.hpp"
#include "workspace/support/null_edge_sink.hpp"
#include "workspace/support/test_slide.hpp"

#include <workspace/rules/detail/polygon_distance.hpp>

#include <algorithm/detail/polygon_centroid.hpp>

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
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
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

OperationParameters relating(const char* regions = "regions") {
    return OperationParameters().setString("regions", regions);
}

// A QuPath-shaped classification property, which gives the object its own label.
std::string qupathClass(const std::string& name) {
    return R"("objectType":"annotation","classification":{"name":")" + name + R"(","color":[200,0,0]})";
}

// The producer measurement `area`.
std::string areaOf(int64_t area) { return R"("measurements.area":)" + std::to_string(area); }

// Counts the regions the stage `classify` called `label`.
OperationParameters classRelating(const char* label = "large") {
    return relating().setString("label", label).setString("labelledBy", "classify");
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

// The regions of the all-pairs test: stars of twelve vertices, one in each twelfth of the turn, 40
// to 200 from their centre, so concave and simple, on a 2000 x 2000 field, where some overlap. Every
// third has a square hole about its centre. No two of a set have one anchor, nor have the cells.
// The generator's own numbers are used: the standard fixes them for a seed, and not those of its
// distributions.
class RandomShapes {
public:
    std::vector<Shape> regions(size_t count) {
        return distinct(count, [this](size_t i) {
            const Point64 centre = centreOnField();
            Outline star;
            for (int k = 0; k < 12; ++k) {
                const double angle = 3.14159265358979 * (2.0 * k + static_cast<double>(below(100)) / 100.0) / 12.0;
                const double radius = 40.0 + static_cast<double>(below(161));
                star.push_back({centre.x + std::llround(radius * std::cos(angle)),
                                centre.y + std::llround(radius * std::sin(angle))});
            }
            Shape shape{star};
            if (i % 3 == 0) shape.push_back(rectangle(centre.x - 15, centre.y - 15, centre.x + 15, centre.y + 15));
            return shape;
        });
    }
    std::vector<Shape> cells(size_t count) {
        return distinct(count, [this](size_t) {
            const Point64 centre = centreOnField();
            const int64_t w = 3 + below(15);
            const int64_t h = 3 + below(15);
            // A quadrilateral with a vertex on each side of the centre.
            return Shape{{{centre.x - w, centre.y + below(3)},
                          {centre.x + below(3), centre.y - h},
                          {centre.x + w, centre.y - below(3)},
                          {centre.x - below(3), centre.y + h}}};
        });
    }

private:
    int64_t below(uint32_t n) { return static_cast<int64_t>(random_() % n); }
    Point64 centreOnField() {
        const int64_t x = 200 + below(1600);
        const int64_t y = 200 + below(1600);
        return {x, y};
    }
    template <typename Make>
    static std::vector<Shape> distinct(size_t count, Make make) {
        std::set<std::pair<int64_t, int64_t>> anchors;
        std::vector<Shape> out;
        while (out.size() < count) {
            Shape shape = make(out.size());
            Polygon outer;
            outer.addRing(shape.front().data(), static_cast<int64_t>(shape.front().size()), false);
            if (anchors.insert({outer.anchor().x, outer.anchor().y}).second) out.push_back(std::move(shape));
        }
        return out;
    }

    std::mt19937 random_{20261231u};
};

// The smallest distance between any two edges of the two sets, every pair looked at.
double allPairs(const std::vector<detail::OutlineEdge>& a, const std::vector<detail::OutlineEdge>& b) {
    double smallest = std::numeric_limits<double>::infinity();
    for (const detail::OutlineEdge& ea : a) {
        for (const detail::OutlineEdge& eb : b) smallest = std::min(smallest, detail::squaredEdgeDistance(ea, eb));
    }
    return std::sqrt(smallest);
}

// Objects in memory; counts the queries.
class CountingObjects : public ObjectSource {
public:
    explicit CountingObjects(std::vector<ObjectRecord> records) : objects_(std::move(records)) {}
    CursorPtr query(const ObjectQuery& query) override {
        ++queries;
        return objects_.query(query);
    }
    int64_t count(const ObjectQuery& query) const override { return objects_.count(query); }
    bool get(ObjectId id, ObjectRecord& out) const override { return objects_.get(id, out); }

    int queries = 0;

private:
    FakeObjectSource objects_;
};

// A vocabulary with the one label "Tumour", id 1.
class OneLabel : public LabelResolver {
public:
    LabelId find(const char* name) const override {
        return std::string(name) == "Tumour" ? LabelId(1) : LabelId();
    }
    LabelId add(const char*) override { throw InvalidArgumentError("the rule adds no label"); }
    const char* nameOf(LabelId) const override { return "Tumour"; }
};

// A context over objects in memory, whose regions are on layer 1. It cancels its own token when the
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
    OneLabel labels_;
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

// A workspace whose layer `regions` lies above its layer `cells`, both imported.
class ObjectRelate : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // `pixelSize` above 0 is the workspace's pixel size in micrometres.
    void open(const std::vector<Shape>& regionShapes, const std::vector<Shape>& cellShapes, double pixelSize = 0.0,
              const std::vector<std::string>& regionProperties = {}) {
        fs::create_directories(dir.path());
        const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 0).u8string();
        const std::string path = (dir.path() / "ws").u8string();
        workspace = pixelSize > 0.0
                        ? Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults(), pixelSize)
                        : Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults());
        regions = import("regions", workspace->layers().pixelLayer(), regionShapes, regionProperties);
        cells = import("cells", regions, cellShapes);
    }
    void openHandScene(double pixelSize = 0.0) { open(handRegions(), handCells(), pixelSize); }

    // Declares a layer and fills it from the shapes. A class the vocabulary does not hold is
    // registered.
    LayerId import(const std::string& name, LayerId parent, const std::vector<Shape>& shapes,
                   const std::vector<std::string>& properties = {}) {
        const LayerId layer = workspace->layerLifecycle().declareSemantic(name.c_str(), parent);
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(shapes, properties));
        StageDefinition def(("import-" + name).c_str());
        def.writesLayer(layer).importsFile(ImportKind::GeoJson, path.c_str()).importPolicy(ImportPolicy::Permissive);
        StageRunner(*workspace, workspace->stages().declare(def)).run();
        return layer;
    }

    StageDefinition definition(const OperationParameters& parameters, const char* stage = "relate") const {
        StageDefinition def(stage);
        def.selectsObjects(ObjectQuery().layer(cells)).readsLayer(regions).objectRule(kRelate, parameters);
        return def;
    }

    // The stage, depending on `classify`.
    StageDefinition classDefinition(const OperationParameters& parameters) const {
        StageDefinition def = definition(parameters);
        def.dependsOn("classify");
        return def;
    }

    // Declares and runs a classifier of the regions by area: `above` from the cut-off up, else "small".
    StageId classify(double cutoff, const char* above = "large", const char* stage = "classify") {
        const char* const classes[] = {"small", above};
        StageDefinition def(stage);
        def.selectsObjects(ObjectQuery().layer(regions))
            .objectRule("object.threshold_classes", OperationParameters()
                                                        .setString("measurement", "area")
                                                        .setDoubleArray("cutoffs", &cutoff, 1)
                                                        .setStringArray("classes", classes, 2));
        return run(def);
    }

    // A stage that writes the dark discs of the blob slide to `cells`.
    StageDefinition segmentation() const {
        PipelineSpec spec;
        spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
        spec.operation("pixel.threshold_fixed",
                       OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
        spec.operation("segment.connected_components", OperationParameters());
        StageDefinition def("segment");
        def.writesLayer(cells).pipeline(spec);
        return def;
    }

    std::vector<ObjectRecord> recordsOf(LayerId layer) const {
        std::vector<ObjectRecord> records;
        const StorePtr store = workspace->store();
        const CursorPtr cursor = store->objects().query(ObjectQuery().layer(layer));
        while (cursor->next()) records.push_back(cursor->current());
        return records;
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

TEST_F(ObjectRelate, AnUnfinishedEdgeOfAnotherCellIsNotTheCellsOwn) {
    // The boxes of the two cells overlap, and only the first has the hidden parent row.
    constexpr Point64 kOther{15, 15};
    open(handRegions(), {squareAt(kA), squareAt(kOther)});
    const StageId unfinished = workspace->stages().declare(definition(relating(), "unfinished"));
    {
        const EdgeWriterPtr writer = workspace->store()->edges().writerForStage(unfinished);
        writer->assertParent(cell(kA), region(kR2));
        writer->flush();
    }
    run(relating());
    expectNoParent(kA);
    expectParent(kOther, kR1);
}

TEST_F(ObjectRelate, OfTwoRegionsEquallyNearTheSmallerIdMeasures) {
    // The left region is 100 - 90 = 10 from the cell, and 105 - 90 = 15 from its centroid (105,105).
    // The right one is 120 - 110 = 10 away too; its nearest point to the centroid is its corner
    // (120,102), (15, 3) away.
    constexpr Point64 kCell{100, 100};
    constexpr Point64 kLeft{80, 100};
    constexpr Point64 kRight{120, 92};
    const double left = -15.0;
    const double right = -std::sqrt(234.0);
    open({squareAt(kLeft), squareAt(kRight)}, {squareAt(kCell)});
    const double expected = region(kLeft) < region(kRight) ? left : right;
    expectFigures(figures(run(relating()), kCell), measured(0, -10, expected), "the cell");

    // The same in memory, in both orders of the cursor.
    const StorePtr store = workspace->store();
    const ObjectRecord first = rec(1, kLeft.x, kLeft.y, 10);
    const ObjectRecord second = rec(1, kRight.x, kRight.y, 10);
    for (const bool swapped : {false, true}) {
        SCOPED_TRACE(swapped);
        CountingObjects objects(swapped ? std::vector<ObjectRecord>{second, first}
                                        : std::vector<ObjectRecord>{first, second});
        MemoryContext context(objects, store->annotations());
        const ObjectRulePtr rule = OperationCatalog::instance().createRule(kRelate, relating());
        rule->prepare(context, ObjectQuery().layer(LayerId(2)));
        const ObjectRecord object = rec(2, kCell.x, kCell.y, 10);
        FigureSink sink;
        EXPECT_TRUE(rule->apply(context.view(object), sink));
        expectFigures(sink.figures, measured(0, -10, first.id() < second.id() ? left : right), "in memory");
    }
}

TEST_F(ObjectRelate, CancellationAmongTheCandidatesStopsTheObject) {
    open({}, {squareAt(kA)});
    const StorePtr store = workspace->store();
    CountingObjects objects(std::vector<ObjectRecord>(1000, rec(1, 13, 0, 10)));
    const ObjectRecord object = rec(2, 0, 0, 10);
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kRelate, relating());
    {
        MemoryContext context(objects, store->annotations());
        rule->prepare(context, ObjectQuery().layer(LayerId(2)));
        context.cancelAt = context.asked + 100;
        FigureSink sink;
        EXPECT_THROW(rule->apply(context.view(object), sink), CancelledError);
        EXPECT_EQ(context.asked, context.cancelAt) << "the search went on after the cancellation";
        EXPECT_TRUE(sink.figures.empty());
    }
    // The pass over the regions before the first object stops as well.
    MemoryContext context(objects, store->annotations());
    context.cancelAt = 100;
    EXPECT_THROW(rule->prepare(context, ObjectQuery().layer(LayerId(2))), CancelledError);
    EXPECT_EQ(context.asked, 100);
}

TEST_F(ObjectRelate, WithoutARegionToFindNoObjectCostsAQuery) {
    open({}, {squareAt(kA)});
    const StorePtr store = workspace->store();
    const auto queriesOfAnObject = [&](std::vector<ObjectRecord> records, const OperationParameters& parameters,
                                       const Figures& expected) {
        CountingObjects objects(std::move(records));
        MemoryContext context(objects, store->annotations());
        const ObjectRulePtr rule = OperationCatalog::instance().createRule(kRelate, parameters);
        rule->prepare(context, ObjectQuery().layer(LayerId(2)));
        const int before = objects.queries;
        const ObjectRecord object = rec(2, 0, 0, 10);
        FigureSink sink;
        EXPECT_TRUE(rule->apply(context.view(object), sink));
        expectFigures(sink.figures, expected, "the object");
        return objects.queries - before;
    };
    const OperationParameters tumour = relating().setString("label", "Tumour");
    EXPECT_EQ(queriesOfAnObject({}, relating(), bare(0)), 0) << "no region";
    EXPECT_EQ(queriesOfAnObject({rec(1, 13, 0, 10, 1)}, relating().setString("label", "Necrosis"), bare(0)), 0)
        << "a label the vocabulary does not hold";
    EXPECT_EQ(queriesOfAnObject({rec(1, 13, 0, 10, 2)}, tumour, bare(0)), 0) << "a label no region has";
    // The count sees the queries there are.
    EXPECT_GT(queriesOfAnObject({rec(1, 13, 0, 10, 1)}, tumour, measured(0, -3, -8)), 0);
}

TEST_F(ObjectRelate, TheRegionsOwnLabelCounts) {
    // In the Stroma region, 210 - 100 = 110 from the Tumour one, and its centroid 115.
    constexpr Point64 kInStroma{210, 40};
    // Between them, 20 from the Stroma region and 70 from the Tumour one; its centroid is 75 from it.
    constexpr Point64 kNearStroma{170, 40};
    open(handRegions(), {squareAt(kA), squareAt(kInStroma), squareAt(kNearStroma)}, 0.0,
         {qupathClass("Tumour"), qupathClass("Stroma")});
    const StageId id = run(relating().setString("label", "Tumour"));
    expectFigures(figures(id, kA), handA(), "A");
    expectParent(kA, kR1);
    expectFigures(figures(id, kInStroma), measured(0, -110, -115), "the cell in Stroma");
    expectNoParent(kInStroma);
    expectFigures(figures(id, kNearStroma), measured(0, -70, -75), "the cell near Stroma");
    expectNoParent(kNearStroma);
}

TEST_F(ObjectRelate, TheRegionsOwnLabelAndAnAssertedOneAreToldApart) {
    constexpr Point64 kInStroma{210, 40};
    open(handRegions(), {squareAt(kA), squareAt(kInStroma)}, 0.0,
         {qupathClass("Tumour") + "," + areaOf(9600), qupathClass("Stroma") + "," + areaOf(10000)});
    // The classifier calls the Stroma region Tumour, so both carry that label.
    classify(9800, "Tumour");
    LabelId tumour;
    {
        const StorePtr store = workspace->store();
        ASSERT_TRUE(store->vocabulary().find("Tumour", tumour));
        ASSERT_EQ(store->objects().count(ObjectQuery().layer(regions).label(tumour)), 2);
    }
    StageId id = run(relating().setString("label", "Tumour"));
    expectFigures(figures(id, kA), handA(), "A, own label");
    expectParent(kA, kR1);
    expectFigures(figures(id, kInStroma), measured(0, -110, -115), "the cell in Stroma, own label");
    expectNoParent(kInStroma);

    // Only the Stroma region is in the classifier's bin. The cell in it is 10 inside, and A is
    // 200 - 20 = 180 from it.
    id = run(classDefinition(classRelating("Tumour")));
    expectFigures(figures(id, kA), measured(0, -180, -185), "A, asserted");
    expectNoParent(kA);
    expectFigures(figures(id, kInStroma), measured(1, 10, 15), "the cell in Stroma, asserted");
    expectParent(kInStroma, kR2);
}

TEST_F(ObjectRelate, OnlyRegionsOfTheClassifiersClassCount) {
    // R1 is large. The small region is (200,0)-(240,40), with a cell 10 from its left and top sides,
    // 210 - 100 = 110 from R1, its centroid 115. The cell C is 20 from R1.
    constexpr Point64 kInSmall{210, 10};
    open({handRegions()[0], {rectangle(200, 0, 240, 40)}}, {squareAt(kA), squareAt(kInSmall), squareAt(kC)}, 0.0,
         {areaOf(9600), areaOf(1600)});
    classify(5000);
    const StageId id = run(classDefinition(classRelating()));
    expectFigures(figures(id, kA), handA(), "A");
    expectParent(kA, kR1);
    expectFigures(figures(id, kInSmall), measured(0, -110, -115), "the cell in the small region");
    expectNoParent(kInSmall);
    expectFigures(figures(id, kC), handC(), "C");

    // Of the class in bin 0 it is the other way round. A is 200 - 20 = 180 from the small region.
    run(classDefinition(classRelating("small")));
    expectFigures(figures(id, kA), measured(0, -180, -185), "A, small");
    expectNoParent(kA);
    expectFigures(figures(id, kInSmall), measured(1, 10, 15), "the cell in the small region, small");
    expectParent(kInSmall, kR2);
}

TEST_F(ObjectRelate, ALabelNobodyHasGivesOutsideEverywhere) {
    open(handRegions(), handCells(), 0.0, {qupathClass("Tumour"), qupathClass("Stroma")});
    const std::pair<const char*, bool> labels[] = {{"Necrosis", true}, {"No such class", false}};
    for (const auto& [label, inVocabulary] : labels) {
        SCOPED_TRACE(label);
        LabelId id;
        ASSERT_EQ(workspace->store()->vocabulary().find(label, id), inVocabulary);
        const StageId stage = run(relating().setString("label", label));
        EXPECT_EQ(workspace->stages().status(stage), StageStatus::Complete);
        for (const Point64 at : {kA, kB, kC, kD, kE}) {
            expectFigures(figures(stage, at), bare(0), "a cell");
            expectNoParent(at);
        }
    }
}

TEST_F(ObjectRelate, ClassifierRefusals) {
    openHandScene();
    classify(5000);
    const std::string gate = "cannot run: object.relate: parameter ";
    expectRefused(definition(classRelating()),
                  gate + "'labelledBy' names stage \"classify\", which the stage does not declare with dependsOn");
    expectRefused(definition(classRelating().setString("labelledBy", "nowhere")),
                  gate + "'labelledBy' names stage \"nowhere\", which the workspace does not have");
    StageDefinition other = definition(classRelating().setString("labelledBy", "import-regions"));
    other.dependsOn("import-regions");
    expectRefused(other, gate + "'labelledBy' names stage \"import-regions\", which does not run "
                                 "object.threshold_classes");
    expectRefused(classDefinition(classRelating("huge")),
                  gate + "'label' is \"huge\" but stage \"classify\" has the classes \"small\", \"large\"");
}

TEST_F(ObjectRelate, AnEarlierParentSurvives) {
    // The discs of radius 20 centred at 100, 300 and 500 in x and y are nuclei, and a cell expansion
    // attaches each to its cell. The regions lie two layers above them. Four discs lie in the region
    // (50,50)-(350,350). A disc covers the pixels from 20 before its centre to 20 after, so 30 is left
    // to a side before one at 100, and 350 - 321 = 29 to a side after one at 300.
    fs::create_directories(dir.path());
    const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
    workspace = Workspace::create((dir.path() / "ws").u8string().c_str(), slide.c_str(), 0, Configuration::defaults());
    regions = import("regions", workspace->layers().pixelLayer(), {{rectangle(50, 50, 350, 350)}});
    const LayerId expanded = workspace->layerLifecycle().declareSemantic("expanded", regions);
    cells = workspace->layerLifecycle().declareSemantic("nuclei", expanded);
    run(segmentation());
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("segment.expand_cells", OperationParameters()
                                               .setString("nuclei", "nuclei")
                                               .setInt("radiusPx", 10)
                                               .setInt("maximumNucleusSizePx", 120)
                                               .setString("targetLayer", "expanded"));
    StageDefinition expand("expand");
    expand.readsLayerAsRaster("nuclei", cells, LayerRasterContent::ObjectAnchor).writesLayer(expanded).pipeline(spec);
    run(expand);

    const std::vector<ObjectRecord> nuclei = recordsOf(cells);
    ASSERT_EQ(nuclei.size(), 9u);
    const auto parentOf = [&](const ObjectRecord& nucleus) {
        ObjectId parent;
        EXPECT_TRUE(workspace->store()->edges().parentOf(nucleus.id(), parent));
        return parent;
    };
    std::vector<ObjectId> parents;
    for (const ObjectRecord& nucleus : nuclei) {
        parents.push_back(parentOf(nucleus));
        ASSERT_EQ(parents.back().layer(), expanded);
    }

    const StageId id = workspace->stages().declare(definition(relating()));
    StageRunner runner(*workspace, id);
    runner.run();
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    EXPECT_EQ(runner.edgesAsserted(), 0);
    EXPECT_EQ(runner.objectsAnnotated(), 9);
    int inside = 0;
    for (size_t i = 0; i < nuclei.size(); ++i) {
        EXPECT_EQ(parentOf(nuclei[i]), parents[i]);
        const Rect64 box = nuclei[i].boundingBox();
        const Figures found = figures(id, nuclei[i].geometry().anchor());
        ASSERT_EQ(found.size(), 3u);
        const bool held = box.x < 350 && box.y < 350;
        EXPECT_EQ(found.at("region.inside").value, held ? 1.0 : 0.0);
        if (!held) continue;
        ++inside;
        EXPECT_EQ(found.at("region.distance").value, box.x == 80 && box.y == 80 ? 30.0 : 29.0);
    }
    EXPECT_EQ(inside, 4);
    EXPECT_EQ(workspace->store()->edges().parentEdgeCount(), 9);
}

TEST_F(ObjectRelate, StaleWithTheRegionsProducerAndRerunReplacesTheEdges) {
    openHandScene();
    const StageId id = run(relating());
    const StageRegistry& stages = workspace->stages();
    EXPECT_FALSE(stages.isStale(id));
    expectParent(kA, kR1);

    // R1 is now (5,0)-(150,100) without a hole, another object by its anchor. A is 5 from its left side,
    // B 45 - 5 = 40, C 150 - 130 = 20 from the right one, D 10 from the top; the centroids are 5 more.
    constexpr Point64 kMoved{5, 0};
    writeFile(dir.path() / "regions.geojson",
              collection({{rectangle(5, 0, 150, 100)}, {rectangle(200, 0, 300, 100)}}, {}));
    const auto rerun = [&](const char* name) {
        StageId stage;
        ASSERT_TRUE(stages.find(name, stage));
        StageRunner(*workspace, stage).run();
    };
    rerun("import-regions");
    EXPECT_TRUE(stages.isStale(id));
    // The writer of a layer beneath the regions is stale with them, and comes first.
    rerun("import-cells");
    EXPECT_TRUE(stages.isStale(id));

    // The second run meets the edges of the first, which would refuse its own.
    for (int i = 0; i < 2; ++i) {
        StageRunner runner(*workspace, id);
        runner.run();
        EXPECT_FALSE(stages.isStale(id));
        EXPECT_EQ(runner.edgesAsserted(), 4);
    }
    expectFigures(figures(id, kA), measured(1, 5, 10), "A after");
    expectFigures(figures(id, kB), measured(1, 40, 45), "B after");
    expectFigures(figures(id, kC), measured(1, 20, 25), "C after");
    expectFigures(figures(id, kD), measured(1, 10, 15), "D after");
    expectFigures(figures(id, kE), handE(), "E after");
    for (const Point64 at : {kA, kB, kC, kD}) expectParent(at, kMoved);
    expectNoParent(kE);
    // One row a cell, and all of them this stage's.
    EdgeStore& edges = workspace->store()->edges();
    EXPECT_EQ(edges.parentEdgeCount(), 4);
    edges.discardEdgesOfStage(id);
    EXPECT_EQ(edges.parentEdgeCount(), 0);
}

TEST_F(ObjectRelate, StaleWithTheClassifier) {
    open({handRegions()[0], {rectangle(200, 0, 240, 40)}}, {squareAt(kA), squareAt(kC)}, 0.0,
         {areaOf(9600), areaOf(1600)});
    const StageId classes = classify(5000);
    const StageId id = run(classDefinition(classRelating()));
    const StageRegistry& stages = workspace->stages();
    EXPECT_FALSE(stages.isStale(id));
    expectFigures(figures(id, kA), handA(), "A");
    expectParent(kA, kR1);

    // From 10000 up no region is large.
    ASSERT_EQ(classify(10000), classes);
    EXPECT_TRUE(stages.isStale(id));
    StageRunner(*workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    for (const Point64 at : {kA, kC}) {
        expectFigures(figures(id, at), bare(0), "after");
        expectNoParent(at);
    }
}

TEST_F(ObjectRelate, AgreesWithBruteForce) {
    RandomShapes random;
    const std::vector<Shape> regionShapes = random.regions(30);
    open(regionShapes, random.cells(300));
    const StageId id = run(relating());
    const std::vector<ObjectRecord> regionRecords = recordsOf(regions);
    const std::vector<ObjectRecord> cellRecords = recordsOf(cells);
    ASSERT_EQ(regionRecords.size(), 30u);
    ASSERT_EQ(cellRecords.size(), 300u);
    std::vector<std::vector<detail::OutlineEdge>> regionEdges;
    for (const ObjectRecord& r : regionRecords) regionEdges.push_back(detail::outlineEdges(r.geometry()));

    int held = 0;
    int heldBySeveral = 0;
    int outside = 0;
    int across = 0;
    for (const ObjectRecord& object : cellRecords) {
        const Point64 at = object.geometry().anchor();
        const std::vector<detail::OutlineEdge> outline = detail::outlineEdges(object.geometry());
        // By index: the holder with the smallest id, and the region nearest by its outline.
        size_t holder = regionRecords.size();
        size_t nearest = regionRecords.size();
        double nearestDistance = std::numeric_limits<double>::infinity();
        int holders = 0;
        for (size_t i = 0; i < regionRecords.size(); ++i) {
            const ObjectRecord& r = regionRecords[i];
            if (r.geometry().contains(at)) {
                ++holders;
                if (holder == regionRecords.size() || r.id() < regionRecords[holder].id()) holder = i;
            }
            const double distance = allPairs(outline, regionEdges[i]);
            if (nearest == regionRecords.size() || distance < nearestDistance ||
                (distance == nearestDistance && r.id() < regionRecords[nearest].id())) {
                nearest = i;
                nearestDistance = distance;
            }
        }
        const bool inside = holders > 0;
        const size_t measuredTo = inside ? holder : nearest;
        const double distance = allPairs(outline, regionEdges[measuredTo]);
        double x = 0.0;
        double y = 0.0;
        detail::centroidOf(object.geometry(), x, y);
        const detail::OutlineEdge centroid{{x, y}, {x, y}};
        const double centroidDistance = allPairs({centroid}, regionEdges[measuredTo]);
        const double sign = inside ? 1.0 : -1.0;
        expectFigures(figures(id, at), measured(inside ? 1 : 0, sign * distance, sign * centroidDistance),
                      (std::to_string(at.x) + ", " + std::to_string(at.y)).c_str());
        if (inside) {
            expectParent(at, regionRecords[holder].geometry().anchor());
        } else {
            expectNoParent(at);
        }
        ++(inside ? held : outside);
        if (holders > 1) ++heldBySeveral;
        if (distance == 0.0) ++across;
    }
    // The scene holds every case.
    EXPECT_GT(held, 20);
    EXPECT_GT(heldBySeveral, 5);
    EXPECT_GT(outside, 20);
    EXPECT_GT(across, 5);
}

TEST_F(ObjectRelate, IdenticalAtTwoTileSizes) {
    // Nine discs of radius 20 centred at 100, 300 and 500 in x and y, found by a segmentation. The
    // tile seams at 320 and 512 (64 px) and at 514 (257 px) cut discs. The first region holds the
    // discs at 100 and 300 in x and y, but the one at (300,300) lies in its hole. The second
    // region's lower side, y = 110, crosses the disc at (500,100), whose anchor is above it.
    fs::create_directories(dir.path());
    const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
    struct Found {
        Figures figures;
        ObjectId parent;
    };
    std::map<std::pair<int64_t, int64_t>, Found> byAnchor[2];
    const int32_t tileSizes[] = {64, 257};
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(tileSizes[i]);
        const Configuration config = ConfigurationBuilder(Configuration::defaults())
                                         .tileSize(tileSizes[i], tileSizes[i])
                                         .tileSizeFromSlide(false)
                                         .build();
        const std::string path = (dir.path() / ("ws" + std::to_string(tileSizes[i]))).u8string();
        workspace = Workspace::create(path.c_str(), slide.c_str(), 0, config);
        regions = import("regions", workspace->layers().pixelLayer(),
                         {{rectangle(50, 50, 350, 350), rectangle(270, 270, 330, 330)}, {rectangle(400, 0, 600, 110)}});
        cells = workspace->layerLifecycle().declareSemantic("cells", regions);
        run(segmentation());
        const StageId id = run(relating());
        for (const ObjectRecord& disc : recordsOf(cells)) {
            const Point64 at = disc.geometry().anchor();
            Found& found = byAnchor[i][{at.x, at.y}];
            found.figures = figures(id, at);
            workspace->store()->edges().parentOf(disc.id(), found.parent);  // stays invalid without one
        }
        workspace->close();
        workspace.reset();
    }

    ASSERT_EQ(byAnchor[0].size(), 9u);
    EXPECT_EQ(byAnchor[1].size(), 9u);
    std::map<std::string, int> discs;
    for (const auto& [at, expected] : byAnchor[0]) {
        SCOPED_TRACE(std::to_string(at.first) + ", " + std::to_string(at.second));
        ASSERT_EQ(expected.figures.size(), 3u);
        const bool inside = expected.figures.at("region.inside").value == 1.0;
        EXPECT_EQ(expected.parent.isValid(), inside);
        ++discs[inside ? "inside" : "outside"];
        if (expected.figures.at("region.distance").value == 0.0) ++discs["across"];
        const auto other = byAnchor[1].find(at);
        ASSERT_NE(other, byAnchor[1].end()) << "no such object at the other tile size";
        EXPECT_EQ(other->second.parent, expected.parent);
        ASSERT_EQ(other->second.figures.size(), expected.figures.size());
        for (const auto& [name, figure] : expected.figures) {
            ASSERT_EQ(other->second.figures.count(name), 1u) << name;
            EXPECT_EQ(other->second.figures.at(name).value, figure.value) << name;  // bit for bit
            EXPECT_EQ(other->second.figures.at(name).unit, figure.unit) << name;
        }
    }
    EXPECT_EQ(discs, (std::map<std::string, int>{{"inside", 4}, {"outside", 5}, {"across", 1}}));
}
