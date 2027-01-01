// Requirements: UR-SPA-1, UR-STG-14
// The built-in rule object.neighbours run by StageRunner: the objects of a layer within a radius of
// each selected object, edge to edge, are counted, and the nearest one's distances are asserted.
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

// `properties` holds the members of each feature's properties object; empty for none.
std::string collection(const std::vector<Outline>& outlines, const std::vector<std::string>& properties = {}) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < outlines.size(); ++i) {
        if (i > 0) out += ",";
        out += R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[)";
        for (const Point64& p : outlines[i]) out += "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "],";
        const Point64& first = outlines[i].front();
        out += "[" + std::to_string(first.x) + "," + std::to_string(first.y) + R"(]]]},"properties":{)" +
               (properties.empty() ? std::string() : properties[i]) + "}}";
    }
    return out + "]}";
}

OperationParameters radius(double px) { return OperationParameters().setDouble("radiusPx", px); }

// The producer measurements `score` and `other` of a cell.
std::string scored(const std::string& score, const std::string& other = "0.1") {
    return R"("measurements.score":)" + score + R"(,"measurements.other":)" + other;
}

// Counts the cells the stage `classify` called `label`.
OperationParameters classRadius(double px, const char* label = "positive") {
    return radius(px).setString("label", label).setString("labelledBy", "classify");
}

int64_t cross(Point64 o, Point64 a, Point64 b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

// The convex hull without collinear points; fewer than three points when they lie on one line.
Outline hullOf(Outline points) {
    std::sort(points.begin(), points.end(),
              [](Point64 a, Point64 b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    // The lower chain from left to right, then the upper one from right to left.
    const auto chain = [](const auto first, const auto last) {
        Outline out;
        for (auto p = first; p != last; ++p) {
            while (out.size() >= 2 && cross(out[out.size() - 2], out.back(), *p) <= 0) out.pop_back();
            out.push_back(*p);
        }
        out.pop_back();  // the first point of the other chain
        return out;
    };
    Outline hull = chain(points.begin(), points.end());
    const Outline upper = chain(points.rbegin(), points.rend());
    hull.insert(hull.end(), upper.begin(), upper.end());
    return hull;
}

// The hulls of six random points each in a disc of radius 20 placed on a 2000 x 2000 field, no
// two with one anchor. The generator's own numbers are used: the standard fixes them for a seed,
// and not those of its distributions.
std::vector<Outline> randomHulls(size_t count) {
    std::mt19937 random(20261231u);
    const auto below = [&random](uint32_t n) { return static_cast<int64_t>(random() % n); };
    std::set<std::pair<int64_t, int64_t>> anchors;
    std::vector<Outline> hulls;
    while (hulls.size() < count) {
        const Point64 centre{20 + below(1960), 20 + below(1960)};
        Outline points;
        while (points.size() < 6) {
            const int64_t dx = below(41) - 20;
            const int64_t dy = below(41) - 20;
            if (dx * dx + dy * dy <= 400) points.push_back({centre.x + dx, centre.y + dy});
        }
        const Outline hull = hullOf(points);
        if (hull.size() < 3) continue;
        Polygon polygon;
        polygon.addRing(hull.data(), static_cast<int64_t>(hull.size()), false);
        if (anchors.insert({polygon.anchor().x, polygon.anchor().y}).second) hulls.push_back(hull);
    }
    return hulls;
}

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

// A vocabulary that holds nothing.
class NoLabels : public LabelResolver {
public:
    LabelId find(const char*) const override { return LabelId(); }
    LabelId add(const char*) override { throw InvalidArgumentError("the rule adds no label"); }
    const char* nameOf(LabelId) const override { return ""; }
};

// A context over objects in memory, on layer 1. Its classifier has the classes "negative" and
// "positive", and its vocabulary holds neither. It cancels its own token when the rule asks for
// the token for the `cancelAt`th time; 0 for never.
class MemoryContext : public RuleContext {
public:
    MemoryContext(ObjectSource& objects, const AnnotationStore& notes, int64_t cancelAt = 0)
        : objects_(objects), notes_(notes), cancelAt_(cancelAt), token_(source_.token()) {}
    ObjectSource& objects() const override { return objects_; }
    ObjectView view(const ObjectRecord& record) const override { return ObjectView(record, notes_); }
    LabelResolver& labels() override { return labels_; }
    StageId stageNamed(const char*) const override { return StageId(1); }
    LayerId layerNamed(const char*) const override { return LayerId(1); }
    bool stageRule(StageId, const char*& name, OperationParameters& parameters) const override {
        const double cutoff = 0.5;
        const char* const classes[] = {"negative", "positive"};
        name = "object.threshold_classes";
        parameters = OperationParameters()
                         .setString("measurement", "score")
                         .setDoubleArray("cutoffs", &cutoff, 1)
                         .setStringArray("classes", classes, 2);
        return true;
    }
    bool pixelSizeMicrometres(double&) const override { return false; }
    const CancellationToken& cancellation() const override {
        if (++asked_ == cancelAt_) source_.cancel();
        return token_;
    }
    EdgeSink& edges() override { return edges_; }
    LayerId parentLayer(LayerId) const override { return LayerId(); }
    bool parentOf(ObjectId, ObjectId&) const override { return false; }
    RasterSink* raster() override { return nullptr; }
    Rect64 sceneRect() const override { return {0, 0, 0, 0}; }
    int64_t memoryCeilingBytes() const override { return int64_t(2) << 30; }
    int64_t asked() const { return asked_; }

private:
    ObjectSource& objects_;
    const AnnotationStore& notes_;
    int64_t cancelAt_;
    NoLabels labels_;
    testing_support::NullEdgeSink edges_;
    mutable CancellationSource source_;
    CancellationToken token_;
    mutable int64_t asked_ = 0;
};

// Objects that must not be read.
class UnreadObjects : public ObjectSource {
public:
    CursorPtr query(const ObjectQuery&) override { throw InvalidArgumentError("the store was queried"); }
    int64_t count(const ObjectQuery&) const override { throw InvalidArgumentError("the store was counted"); }
    bool get(ObjectId, ObjectRecord&) const override { throw InvalidArgumentError("the store was read"); }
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

// A workspace on a slide without a pixel size; open() gives it the layer `cells`, imported.
class ObjectNeighbours : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // `pixelSize` above 0 is the workspace's pixel size in micrometres.
    void open(const std::vector<Outline>& outlines, double pixelSize = 0.0,
              const std::vector<std::string>& properties = {}, int32_t side = 600) {
        fs::create_directories(dir.path());
        const std::string slide =
            testing_support::writeBlobSlide(dir.path() / "slide.tif", side, side, 1, 0).u8string();
        const std::string path = (dir.path() / "ws").u8string();
        workspace = pixelSize > 0.0
                        ? Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults(), pixelSize)
                        : Workspace::create(path.c_str(), slide.c_str(), 0, Configuration::defaults());
        cells = import("cells", outlines, properties);
    }

    // As open(), each cell with its scores.
    void openScored(const std::vector<Outline>& outlines, const std::vector<std::string>& scores) {
        open(outlines, 0.0, scores);
    }

    // Declares a layer and fills it from the outlines.
    LayerId import(const std::string& name, const std::vector<Outline>& outlines,
                   const std::vector<std::string>& properties = {}) {
        const LayerId layer =
            workspace->layerLifecycle().declareSemantic(name.c_str(), workspace->layers().pixelLayer());
        const std::string path = (dir.path() / (name + ".geojson")).u8string();
        writeFile(fs::u8path(path), collection(outlines, properties));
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

    // Declares and runs a classifier of the cells: "positive" from the cut-off up, else "negative".
    StageId classify(double cutoff = 0.5, const char* stage = "classify", const char* measurement = "score") {
        const char* const classes[] = {"negative", "positive"};
        StageDefinition def(stage);
        def.selectsObjects(ObjectQuery().layer(cells))
            .objectRule("object.threshold_classes", OperationParameters()
                                                        .setString("measurement", measurement)
                                                        .setDoubleArray("cutoffs", &cutoff, 1)
                                                        .setStringArray("classes", classes, 2));
        return run(def);
    }

    // The stage, depending on `classify`.
    StageDefinition classDefinition(const OperationParameters& parameters) const {
        StageDefinition def = definition(parameters);
        def.dependsOn("classify");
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

TEST_F(ObjectNeighbours, OnlyTheNamedClassCounts) {
    // A, a cell 1 px to its right, and a positive one 5 px below A.
    constexpr Point64 kNear{11, 0};
    constexpr Point64 kBelow{0, 15};
    openScored({squareAt(kA), squareAt(kNear), squareAt(kBelow)}, {scored("0.9"), scored("0.1"), scored("0.9")});
    classify();
    const StageId id = run(classDefinition(classRadius(8)));
    // A: the positive cell below, 15 - 10 = 5 away, centroids 15 apart. The negative one is nearer.
    expectFigures(figures(id, kA), found(1, 0, 5, 15), "A");
    expectFigures(figures(id, kBelow), found(1, 0, 5, 15), "the cell below");
    // The class is the neighbour's, not the object's: a negative cell counts its positive ones, A at
    // 1 and the one below at (1, 5).
    expectFigures(figures(id, kNear), found(2, 0, 1, 11), "the negative cell");

    // Of the class in bin 0, A and the cell below each have the one, and it has none.
    run(classDefinition(classRadius(8, "negative")));
    expectFigures(figures(id, kA), found(1, 0, 1, 11), "A, negatives");
    expectFigures(figures(id, kBelow), found(1, 0, std::sqrt(26.0), std::sqrt(121.0 + 225.0)), "below, negatives");
    expectFigures(figures(id, kNear), alone(), "the negative cell, negatives");
}

TEST_F(ObjectNeighbours, TheSameLabelFromAnotherStageDoesNotCount) {
    // `classify` calls A positive and B negative. `again` calls both positive.
    openScored({squareAt(kA), squareAt(kB)}, {scored("0.9", "0.9"), scored("0.1", "0.9")});
    classify();
    classify(0.5, "again", "other");
    // Both carry the label, so the label alone would not tell them apart.
    LabelId positive;
    {
        const StorePtr store = workspace->store();
        ASSERT_TRUE(store->vocabulary().find("positive", positive));
        ASSERT_EQ(store->objects().count(ObjectQuery().layer(cells).label(positive)), 2);
    }
    const StageId id = run(classDefinition(classRadius(5)));
    expectFigures(figures(id, kA), alone(), "A");
    expectFigures(figures(id, kB), found(1, 0, 3, 13), "B");
}

TEST_F(ObjectNeighbours, AClassNobodyHasGivesZeroEverywhere) {
    openScored(handScene(), std::vector<std::string>(5, scored("0.1")));
    classify();
    const StageId id = run(classDefinition(classRadius(10)));
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    for (const Point64 at : {kA, kB, kC, kD, kE}) expectFigures(figures(id, at), alone(), "a cell");
}

TEST_F(ObjectNeighbours, ALabelTheVocabularyDoesNotHoldIsAnEmptyPool) {
    // A classifier that ran has registered its classes, so only a context in memory shows this.
    open({squareAt(kA)});
    const StorePtr store = workspace->store();
    UnreadObjects objects;
    MemoryContext context(objects, store->annotations());
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kNeighbours, classRadius(5));
    rule->prepare(context, ObjectQuery().layer(LayerId(1)));
    const ObjectRecord cell = rec(1, 0, 0, 10);
    FigureSink sink;
    EXPECT_TRUE(rule->apply(context.view(cell), sink));
    expectFigures(sink.figures, alone(), "the cell");
}

TEST_F(ObjectNeighbours, ClassifierRefusals) {
    openScored(handScene(), std::vector<std::string>(5, scored("0.9")));
    classify();
    const std::string gate = "cannot run: object.neighbours: parameter ";
    expectRefused(definition(classRadius(5)),
                  gate + "'labelledBy' names stage \"classify\", which the stage does not declare with dependsOn");
    expectRefused(definition(classRadius(5).setString("labelledBy", "nowhere")),
                  gate + "'labelledBy' names stage \"nowhere\", which the workspace does not have");
    // The runner refuses a dependency no stage has before it asks the rule.
    StageDefinition unknown = definition(classRadius(5).setString("labelledBy", "nowhere"));
    unknown.dependsOn("nowhere");
    expectRefused(unknown, "cannot run: its dependency \"nowhere\" is not declared");

    // A stage with another rule, and one without a rule.
    const LayerId regions = import("regions", {rectangle(0, 0, 300, 300)});
    StageDefinition score("score");
    score.selectsObjects(ObjectQuery().layer(regions))
        .objectRule("object.score", OperationParameters()
                                        .setString("cells", "cells")
                                        .setString("classes", "classify")
                                        .setInt("bins", 2)
                                        .setString("prefix", "ki67"));
    score.readsLayer(cells).dependsOn("classify");
    run(score);
    for (const char* stage : {"score", "import-cells"}) {
        StageDefinition other = definition(classRadius(5).setString("labelledBy", stage));
        other.dependsOn(stage);
        expectRefused(other, gate + "'labelledBy' names stage \"" + stage +
                                 "\", which does not run object.threshold_classes");
    }

    // Names are compared exactly.
    for (const char* label : {"strong", "Positive"}) {
        expectRefused(classDefinition(classRadius(5, label)),
                      gate + "'label' is \"" + label +
                          "\" but stage \"classify\" has the classes \"negative\", \"positive\"");
    }
    expectRefused(classDefinition(classRadius(5).setString("classMeasurement", "grade")),
                  gate + "'classMeasurement' is \"grade\" but stage \"classify\" asserts \"class\"");
}

TEST_F(ObjectNeighbours, StaleWithTheClassifier) {
    // A 0.9, B 0.6; C, D and E 0.1.
    openScored(handScene(), {scored("0.9"), scored("0.6"), scored("0.1"), scored("0.1"), scored("0.1")});
    const StageId classes = classify();
    const StageId id = run(classDefinition(classRadius(3)));
    const StageRegistry& stages = workspace->stages();
    EXPECT_FALSE(stages.isStale(id));
    expectFigures(figures(id, kA), found(1, 0, 3, 13), "A");
    expectFigures(figures(id, kB), found(1, 0, 3, 13), "B");

    // From 0.7 up only A is positive.
    ASSERT_EQ(classify(0.7), classes);
    EXPECT_TRUE(stages.isStale(id));
    StageRunner(*workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    expectFigures(figures(id, kA), alone(), "A after");
    expectFigures(figures(id, kB), found(1, 0, 3, 13), "B after");
}

TEST_F(ObjectNeighbours, OnlyObjectsOfCompletedStagesAreAskedFor) {
    // The runner does not start the stage before the stages it depends on are complete, so the
    // query itself is checked.
    open({squareAt(kA)});
    const StorePtr store = workspace->store();
    FakeObjectSource objects({rec(1, 0, 0, 10), rec(1, 13, 0, 10)});
    MemoryContext context(objects, store->annotations());
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kNeighbours, radius(3));
    rule->prepare(context, ObjectQuery().layer(LayerId(1)).visibility(StageVisibility::IncludeInFlight));
    const ObjectRecord cell = rec(1, 0, 0, 10);
    FigureSink sink;
    EXPECT_TRUE(rule->apply(context.view(cell), sink));
    expectFigures(sink.figures, found(1, 0, 3, 13), "the cell");
    EXPECT_EQ(objects.lastQuery().visibilityValue(), StageVisibility::CompletedOnly);
}

TEST_F(ObjectNeighbours, ACancelledTokenStopsTheRun) {
    open(handScene());
    const StageId id = workspace->stages().declare(definition(radius(10)));
    CancellationSource source;
    source.cancel();
    StageRunner runner(*workspace, id);
    runner.cancellation(source.token());
    EXPECT_THROW(runner.run(), CancelledError);
    EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    for (const Point64 at : {kA, kB, kC, kD, kE}) EXPECT_TRUE(figures(id, at).empty());
}

TEST_F(ObjectNeighbours, CancellationAmongTheCandidatesStopsTheObject) {
    open({squareAt(kA)});
    const StorePtr store = workspace->store();
    FakeObjectSource objects(std::vector<ObjectRecord>(1000, rec(1, 13, 0, 10)));
    MemoryContext context(objects, store->annotations(), 100);
    const ObjectRulePtr rule = OperationCatalog::instance().createRule(kNeighbours, radius(3));
    rule->prepare(context, ObjectQuery().layer(LayerId(1)));
    const ObjectRecord cell = rec(1, 0, 0, 10);
    FigureSink sink;
    EXPECT_THROW(rule->apply(context.view(cell), sink), CancelledError);
    EXPECT_EQ(context.asked(), 100) << "the search went on after the cancellation";
    EXPECT_TRUE(sink.figures.empty());
}

TEST_F(ObjectNeighbours, AgreesWithAllPairs) {
    constexpr double kRadius = 25.0;
    open(randomHulls(300), 0.0, {}, 2000);
    const StageId id = run(radius(kRadius));

    std::vector<ObjectRecord> records;
    {
        const StorePtr store = workspace->store();
        const CursorPtr cursor = store->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) records.push_back(cursor->current());
    }
    ASSERT_EQ(records.size(), 300u);

    int withoutOne = 0;
    int withSeveral = 0;
    int withTouching = 0;
    for (const ObjectRecord& object : records) {
        int count = 0;
        int touching = 0;
        double nearest = std::numeric_limits<double>::infinity();
        const ObjectRecord* neighbour = nullptr;
        for (const ObjectRecord& other : records) {
            if (other.id() == object.id()) continue;
            const double distance = detail::edgeDistance(object.geometry(), other.geometry());
            if (distance > kRadius) continue;
            ++count;
            if (distance == 0.0) ++touching;
            if (neighbour == nullptr || distance < nearest ||
                (distance == nearest && other.id() < neighbour->id())) {
                nearest = distance;
                neighbour = &other;
            }
        }
        Figures expected = alone();
        if (neighbour != nullptr) {
            double x = 0.0;
            double y = 0.0;
            double otherX = 0.0;
            double otherY = 0.0;
            detail::centroidOf(object.geometry(), x, y);
            detail::centroidOf(neighbour->geometry(), otherX, otherY);
            expected = found(count, touching, nearest, std::hypot(otherX - x, otherY - y));
        }
        const Point64 at = object.geometry().anchor();
        expectFigures(figures(id, at), expected, (std::to_string(at.x) + ", " + std::to_string(at.y)).c_str());
        if (count == 0) ++withoutOne;
        if (count > 1) ++withSeveral;
        if (touching > 0) ++withTouching;
    }
    // The scene holds every case.
    EXPECT_GT(withoutOne, 20);
    EXPECT_GT(withSeveral, 20);
    EXPECT_GT(withTouching, 20);
}

TEST_F(ObjectNeighbours, IdenticalAtTwoTileSizes) {
    // Nine discs of radius 20 centred at 100, 300 and 500 in x and y, found by a segmentation. The
    // tile seams at 320 and 512 (64 px) and at 514 (257 px) cut discs. A disc covers the pixels from
    // 20 before its centre to 20 after, so its outline is 41 across and the next disc in its row or
    // column is 200 - 41 = 159 away. One on the diagonal is more than 200 away.
    fs::create_directories(dir.path());
    const std::string slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
    std::map<std::pair<int64_t, int64_t>, Figures> byAnchor[2];
    const int32_t tileSizes[] = {64, 257};
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(tileSizes[i]);
        const Configuration config = ConfigurationBuilder(Configuration::defaults())
                                         .tileSize(tileSizes[i], tileSizes[i])
                                         .tileSizeFromSlide(false)
                                         .build();
        const std::string path = (dir.path() / ("ws" + std::to_string(tileSizes[i]))).u8string();
        workspace = Workspace::create(path.c_str(), slide.c_str(), 0, config);
        cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
        PipelineSpec spec;
        spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
        spec.operation("pixel.threshold_fixed",
                       OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
        spec.operation("segment.connected_components", OperationParameters());
        StageDefinition segment("segment");
        segment.writesLayer(cells).pipeline(spec);
        run(segment);

        const StageId id = run(radius(165));
        std::vector<Point64> anchors;
        {
            const StorePtr store = workspace->store();
            const CursorPtr cursor = store->objects().query(ObjectQuery().layer(cells));
            while (cursor->next()) anchors.push_back(cursor->current().geometry().anchor());
        }
        for (const Point64 at : anchors) byAnchor[i][{at.x, at.y}] = figures(id, at);
        workspace->close();
        workspace.reset();
    }

    ASSERT_EQ(byAnchor[0].size(), 9u);
    std::map<double, int> discsByCount;
    for (const auto& [at, expected] : byAnchor[0]) {
        SCOPED_TRACE(std::to_string(at.first) + ", " + std::to_string(at.second));
        ASSERT_EQ(expected.size(), 4u);
        ++discsByCount[expected.at("neighbours.count").value];
        EXPECT_EQ(expected.at("neighbours.distance").value, 159.0);
        const auto other = byAnchor[1].find(at);
        ASSERT_NE(other, byAnchor[1].end()) << "no such object at the other tile size";
        ASSERT_EQ(other->second.size(), expected.size());
        for (const auto& [name, figure] : expected) {
            ASSERT_EQ(other->second.count(name), 1u) << name;
            EXPECT_EQ(other->second.at(name).value, figure.value) << name;  // bit for bit
            EXPECT_EQ(other->second.at(name).unit, figure.unit) << name;
        }
    }
    EXPECT_EQ(byAnchor[1].size(), 9u);
    // Four corners, four sides and the middle.
    EXPECT_EQ(discsByCount, (std::map<double, int>{{2, 4}, {3, 4}, {4, 1}}));
}
