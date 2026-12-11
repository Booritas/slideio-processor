// Requirements: UR-SEG-11, UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-QA-2
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <detail/refine_pieces.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <slideio/slideio/scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "segment.refine_objects";

int64_t packed(int64_t x, int64_t y) { return (y << 31) | x; }

double measurement(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m) ? m.value() : std::numeric_limits<double>::quiet_NaN();
}

std::string jsonOf(const OperationParameters& parameters) {
    std::string text(static_cast<size_t>(parameters.toJson(nullptr, 0)) + 1, '\0');
    parameters.toJson(&text[0], static_cast<int32_t>(text.size()));
    text.resize(text.size() - 1);
    return text;
}

// The message of what @p run throws, its cause appended; empty when it throws nothing.
std::string failureOf(const std::function<void()>& run) {
    try {
        run();
    } catch (const ProcessorError& e) {
        std::string message = e.what();
        if (e.cause() != nullptr) {
            message += " | ";
            message += e.cause();
        }
        return message;
    }
    return std::string();
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A disc of pixels: those whose centre lies within r of the centre of pixel (cx, cy).
struct Disc {
    int64_t cx;
    int64_t cy;
    int64_t r;
    int64_t squaredDistance(int64_t x, int64_t y) const { return (x - cx) * (x - cx) + (y - cy) * (y - cy); }
    bool contains(int64_t x, int64_t y) const { return squaredDistance(x, y) <= r * r; }
};

// A raw object: the pixels of its discs and rectangles, 4-connected.
struct Shape {
    std::vector<Disc> discs;
    std::vector<Rect64> rects;

    bool contains(int64_t x, int64_t y) const {
        return std::any_of(discs.begin(), discs.end(), [x, y](const Disc& d) { return d.contains(x, y); }) ||
               std::any_of(rects.begin(), rects.end(), [x, y](const Rect64& r) {
                   return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
               });
    }
    // The scene's sample at a pixel of the shape: 200 less the squared
    // distance from the nearest disc centre, 150 on a rectangle. Integers, so
    // the intensity sums are exact in any order and objects merged across
    // seams measure exactly as whole ones.
    double value(int64_t x, int64_t y) const {
        double best = 150.0;
        for (const Disc& d : discs) {
            if (d.contains(x, y)) {
                best = std::max(best, 200.0 - static_cast<double>(d.squaredDistance(x, y)));
            }
        }
        return best;
    }
};

// A level of disjoint raw objects that do not touch, each anchored at the
// top-left corner of its first pixel in row-major order, as a stored object
// is; one Float32 channel holding Shape::value() on the objects and 0 elsewhere.
class Layout {
public:
    Layout(int64_t width, int64_t height, std::vector<Shape> shapes)
        : width_(width), height_(height), owner_(static_cast<size_t>(width * height), -1) {
        anchors_.assign(shapes.size(), -1);
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                for (size_t s = 0; s < shapes.size(); ++s) {
                    if (shapes[s].contains(x, y)) {
                        owner_[static_cast<size_t>(y * width + x)] = static_cast<int32_t>(s);
                        if (anchors_[s] == -1) {
                            anchors_[s] = packed(x, y);
                        }
                    }
                }
            }
        }
        shapes_ = std::move(shapes);
    }

    int32_t shapeAt(int64_t x, int64_t y) const {
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            return -1;
        }
        return owner_[static_cast<size_t>(y * width_ + x)];
    }
    int64_t anchor(int32_t shape) const { return anchors_[static_cast<size_t>(shape)]; }
    int64_t anchorAt(int64_t x, int64_t y) const {
        const int32_t shape = shapeAt(x, y);
        return shape < 0 ? -1 : anchor(shape);
    }
    double pixel(int64_t x, int64_t y) const {
        const int32_t shape = shapeAt(x, y);
        return shape < 0 ? 0.0 : shapes_[static_cast<size_t>(shape)].value(x, y);
    }
    const Shape& shape(int32_t s) const { return shapes_[static_cast<size_t>(s)]; }

    std::shared_ptr<slideio::Scene> scene() const {
        const Layout copy = *this;
        return ts::makeSyntheticScene({{width_, height_, 0, 0}}, {slideio::DataType::DT_Float32},
                                      [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    }
    // The raw layer's anchor raster.
    ts::AnchorSource raw() const {
        const Layout copy = *this;
        return ts::AnchorSource([copy](int64_t x, int64_t y) { return copy.anchorAt(x, y); });
    }
    // A selection raster holding the anchors of @p selected only.
    ts::AnchorSource selection(std::set<int32_t> selected, DataType type = DataType::Int64) const {
        const Layout copy = *this;
        return ts::AnchorSource(
            [copy, selected](int64_t x, int64_t y) -> int64_t {
                const int32_t shape = copy.shapeAt(x, y);
                return shape >= 0 && selected.count(shape) != 0 ? copy.anchor(shape) : -1;
            },
            type);
    }

private:
    int64_t width_;
    int64_t height_;
    std::vector<Shape> shapes_;
    std::vector<int32_t> owner_;
    std::vector<int64_t> anchors_;
};

// The shapes every test uses, on a 160 x 100 level.
constexpr int32_t kSingle = 0; // a disc of radius 10
constexpr int32_t kClump = 1;  // two overlapping discs of radius 12, centres 18 apart
constexpr int32_t kSmall = 2;  // a disc of radius 9
constexpr int32_t kBar = 3;    // an 80 x 6 rectangle, wider than the default size of 64
constexpr int64_t kBarArea = 80 * 6;

Layout standardLayout() {
    std::vector<Shape> shapes(4);
    shapes[kSingle].discs = {{30, 30, 10}};
    shapes[kClump].discs = {{80, 40, 12}, {98, 40, 12}};
    shapes[kSmall].discs = {{135, 70, 9}};
    shapes[kBar].rects = {{10, 82, 80, 6}};
    return Layout(160, 100, std::move(shapes));
}

PipelineSpec specOf(const RefineObjectsParameters& parameters) {
    PipelineSpec spec;
    spec.then(makeRefineObjects(parameters));
    return spec;
}

RefineObjectsParameters defaults() { return RefineObjectsParameters().auxiliaryName("raw"); }

// Splits a selected clump: the distance transform of its mask, flooded.
RefineAction splitAction(const char* binding) {
    return RefineAction()
        .select(binding)
        .addOperation("pixel.distance_transform", OperationParameters().setInt("maximumDistancePx", 16))
        .addOperation("segment.watershed", OperationParameters().setInt("minimumMarkerDistancePx", 3));
}

// Keeps the pixels of a selected object above @p value, as one region per
// connected part.
RefineAction thresholdAction(const char* binding, double value) {
    return RefineAction()
        .select(binding)
        .addOperation("pixel.threshold_fixed", OperationParameters().setDouble("value", value))
        .addOperation("segment.connected_components", OperationParameters());
}

using Rasters = std::vector<std::pair<std::string, TileRasterSource*>>;

// The objects of one run and their provenance tags, in id order.
struct Tagged {
    std::vector<ObjectRecord> objects;
    std::vector<int64_t> provenance;
};

Tagged run(const Layout& layout, const RefineObjectsParameters& parameters, const Rasters& rasters,
           int32_t tileSize = 256) {
    Tagged result;
    result.objects = ts::runWithRasters(layout.scene(), specOf(parameters), tileSize, rasters, 4, &result.provenance);
    return result;
}

// The index of the object anchored at @p anchor, or -1.
int32_t objectAnchoredAt(const std::vector<ObjectRecord>& objects, int64_t anchor) {
    for (size_t i = 0; i < objects.size(); ++i) {
        const Point64 a = objects[i].geometry().anchor();
        if (packed(a.x, a.y) == anchor) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}


// A grid of piece labels spelt row by row, one digit per pixel.
struct Grid {
    int64_t width = 0;
    int64_t height = 0;
    std::vector<int32_t> labels;
};

Grid gridOf(const std::vector<std::string>& rows) {
    Grid grid;
    grid.height = static_cast<int64_t>(rows.size());
    grid.width = static_cast<int64_t>(rows.front().size());
    for (const std::string& row : rows) {
        for (const char c : row) {
            grid.labels.push_back(c - '0');
        }
    }
    return grid;
}

// The exact distance from each pixel of @p mask (true for the object) to the
// centre of the nearest pixel outside it, by brute force; everything beyond
// the grid is outside.
std::vector<float> bruteDistance(const std::vector<bool>& mask, int64_t width, int64_t height) {
    std::vector<float> distance(mask.size(), 0.0f);
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            if (!mask[static_cast<size_t>(y * width + x)]) {
                continue;
            }
            int64_t best = std::numeric_limits<int64_t>::max();
            for (int64_t by = -1; by <= height; ++by) {
                for (int64_t bx = -1; bx <= width; ++bx) {
                    const bool inside = bx >= 0 && by >= 0 && bx < width && by < height &&
                                        mask[static_cast<size_t>(by * width + bx)];
                    if (!inside) {
                        best = std::min(best, (bx - x) * (bx - x) + (by - y) * (by - y));
                    }
                }
            }
            distance[static_cast<size_t>(y * width + x)] = static_cast<float>(std::sqrt(static_cast<double>(best)));
        }
    }
    return distance;
}

} // namespace

TEST(RefineObjects, ParametersRoundTripByNameAndTyped) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRegistered(kName));

    // Defaults, by the typed factory with only the raw binding set.
    const OperationPtr plain = makeRefineObjects(defaults());
    const OperationParameters& p = plain->parameters();
    EXPECT_STREQ(p.getString("auxiliaryName", nullptr), "raw");
    int64_t size = 0;
    EXPECT_TRUE(p.getInt("maximumObjectSizePx", size));
    EXPECT_EQ(size, 64);
    EXPECT_STREQ(p.getString("oversizeObjects", nullptr), "Keep");
    EXPECT_STREQ(p.getString("actions", nullptr), "[]");
    bool tagged = false;
    EXPECT_TRUE(p.getBool("derivedFromEdges", tagged));
    EXPECT_TRUE(tagged);
    int64_t area = -1;
    EXPECT_TRUE(p.getInt("minimumAreaPx", area));
    EXPECT_EQ(area, 0);
    EXPECT_EQ(p.getString("targetLayer", nullptr), nullptr);
    EXPECT_STREQ(plain->name(), kName);
    EXPECT_EQ(plain->arity(), ChannelArity::Joint);
    EXPECT_TRUE(plain->producesObjects());
    EXPECT_EQ(plain->outputType(DataType::Float32), DataType::Int32);
    EXPECT_EQ(plain->outputPlaneCount(3), 1);
    EXPECT_THROW(plain->outputPlaneCount(4), InvalidArgumentError);
    EXPECT_EQ(plain->halo().left, 64);
    EXPECT_EQ(plain->halo().bottom, 64);
    EXPECT_STREQ(plain->provenanceBinding(), "raw");
    EXPECT_EQ(jsonOf(catalog.create(kName, p)->parameters()), jsonOf(p));
    // The same by name from the one required key.
    EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters().setString("auxiliaryName", "raw"))->parameters()),
              jsonOf(p));

    // Every key set, typed; created again by name from its parameters.
    const RefineObjectsParameters typed =
        RefineObjectsParameters()
            .auxiliaryName("raw")
            .maximumObjectSizePx(48)
            .oversizeObjects(OversizeObjects::Drop)
            .addAction(RefineAction().select("junk"))
            .addAction(splitAction("clumps").minimumPieceAreaPx(30).maximumNeckRatio(0.85))
            .derivedFromEdges(false)
            .measurements(MeasurementSelection::geometryOnly())
            .minimumAreaPx(5)
            .targetLayer("refined");
    const OperationPtr op = makeRefineObjects(typed);
    EXPECT_EQ(op->provenanceBinding(), nullptr);
    // The chain's halo: the distance transform's 16 and the watershed's 2 * 32 + 1.
    EXPECT_EQ(op->halo().left, 48 + 16 + 65);
    EXPECT_EQ(op->halo().top, 48 + 16 + 65);
    const OperationPtr again = catalog.create(kName, op->parameters());
    EXPECT_EQ(jsonOf(again->parameters()), jsonOf(op->parameters()));
    EXPECT_EQ(again->halo().left, op->halo().left);
    EXPECT_EQ(again->workingSetBytesPerTile(), op->workingSetBytesPerTile());
    EXPECT_EQ(again->workingSetBytesPerLevelPixel(), op->workingSetBytesPerLevelPixel());

    // The actions spelt by hand, keys in another order and defaults left out,
    // give the same operation.
    const char* handWritten =
        "[{\"select\":\"junk\"},"
        " {\"maximumNeckRatio\":0.85,\"select\":\"clumps\",\"minimumPieceAreaPx\":30,"
        "  \"operations\":[{\"name\":\"pixel.distance_transform\",\"parameters\":{\"maximumDistancePx\":16}},"
        "                 {\"name\":\"segment.watershed\",\"parameters\":{\"minimumMarkerDistancePx\":3}}]}]";
    OperationParameters byName;
    byName.setString("auxiliaryName", "raw")
        .setInt("maximumObjectSizePx", 48)
        .setString("oversizeObjects", "Drop")
        .setString("actions", handWritten)
        .setBool("derivedFromEdges", false)
        .setString("measurements", op->parameters().getString("measurements", ""))
        .setInt("minimumAreaPx", 5)
        .setString("targetLayer", "refined");
    EXPECT_EQ(jsonOf(catalog.create(kName, byName)->parameters()), jsonOf(op->parameters()));

    // Refusals, each naming the key and, for an action, its index.
    const auto refusal = [&catalog](const OperationParameters& parameters) {
        return failureOf([&] { catalog.create(kName, parameters); });
    };
    const auto withActions = [](const char* actions) {
        return OperationParameters().setString("auxiliaryName", "raw").setString("actions", actions);
    };
    std::string message = refusal(OperationParameters());
    EXPECT_TRUE(contains(message, kName) && contains(message, "auxiliaryName")) << message;
    message = refusal(OperationParameters().setString("auxiliaryName", ""));
    EXPECT_TRUE(contains(message, "auxiliaryName")) << message;
    for (const int64_t bad : {0, 4097}) {
        message = refusal(OperationParameters().setString("auxiliaryName", "raw").setInt("maximumObjectSizePx", bad));
        EXPECT_TRUE(contains(message, "maximumObjectSizePx")) << bad << ": " << message;
    }
    message = refusal(OperationParameters().setString("auxiliaryName", "raw").setString("oversizeObjects", "Maybe"));
    EXPECT_TRUE(contains(message, "oversizeObjects")) << message;
    message = refusal(OperationParameters().setString("auxiliaryName", "raw").setInt("minimumAreaPx", -1));
    EXPECT_TRUE(contains(message, "minimumAreaPx")) << message;
    message = refusal(OperationParameters().setString("auxiliaryName", "raw").setInt("unknownKey", 1));
    EXPECT_TRUE(contains(message, "unknownKey")) << message;
    message = refusal(withActions("{}"));
    EXPECT_TRUE(contains(message, "actions")) << message;
    message = refusal(withActions("[{\"select\":\"a\"},"));
    EXPECT_TRUE(contains(message, "actions")) << message;
    message = refusal(withActions("[{\"select\":\"a\"}, {\"operations\":[]}]"));
    EXPECT_TRUE(contains(message, "action 1") && contains(message, "select")) << message;
    message = refusal(withActions("[{\"select\":\"\"}]"));
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "select")) << message;
    message = refusal(withActions("[{\"select\":\"a\",\"colour\":1}]"));
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "colour")) << message;
    message = refusal(withActions("[{\"select\":\"a\",\"minimumPieceAreaPx\":-1}]"));
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "minimumPieceAreaPx")) << message;
    message = refusal(withActions("[{\"select\":\"a\",\"maximumNeckRatio\":1.5}]"));
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "maximumNeckRatio")) << message;
    // A chain BlockChain refuses: an unknown operation, and one not ending in a segmenter.
    message = refusal(withActions(
        "[{\"select\":\"a\"},{\"select\":\"b\",\"operations\":[{\"name\":\"no.such\",\"parameters\":{}}]}]"));
    EXPECT_TRUE(contains(message, "action 1") && contains(message, "no.such")) << message;
    message = refusal(withActions(
        "[{\"select\":\"a\",\"operations\":[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{}}]}]"));
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "BlockChain")) << message;
    // The typed factory refuses what the bag refuses.
    EXPECT_THROW(makeRefineObjects(RefineObjectsParameters()), InvalidArgumentError);
    EXPECT_THROW(makeRefineObjects(defaults().maximumObjectSizePx(0)), InvalidArgumentError);
    EXPECT_THROW(makeRefineObjects(defaults().addAction(RefineAction())), InvalidArgumentError);
    EXPECT_THROW(makeRefineObjects(defaults().addAction(RefineAction().select("a").maximumNeckRatio(-0.5))),
                 InvalidArgumentError);
}

TEST(RefineObjects, ObjectInNoSelectionPassesThroughUnchanged) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    // With no action every raw object leaves unchanged: the 4-connected
    // components of the objects' mask, the oversize bar kept.
    const Tagged refined =
        run(layout, defaults().measurements(MeasurementSelection::geometryOnly()), {{"raw", &raw}});
    PipelineSpec components;
    components.then(makeConnectedComponents(ConnectedComponentsParameters()
                                                .connectivity(Connectivity::FourConnected)
                                                .measurements(MeasurementSelection::geometryOnly())));
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(layout.scene(), components, 256, 4);
    ASSERT_EQ(reference.size(), 4u);
    ts::expectSameObjects(reference, refined.objects, "no action");
    // Each keeps its raw anchor as its identity and its tag.
    for (int32_t s = 0; s < 4; ++s) {
        const int32_t i = objectAnchoredAt(refined.objects, layout.anchor(s));
        ASSERT_GE(i, 0) << s;
        EXPECT_EQ(refined.provenance[static_cast<size_t>(i)], layout.anchor(s)) << s;
    }
    // Across seams, keyed by the raw anchor, the same objects.
    ts::expectSameObjects(reference,
                          run(layout, defaults().measurements(MeasurementSelection::geometryOnly()), {{"raw", &raw}}, 32)
                              .objects,
                          "32-pixel tiles");
    // Measured over input plane 0: the scene's channel 0.
    const Tagged measured = run(layout, defaults(), {{"raw", &raw}});
    const int32_t bar = objectAnchoredAt(measured.objects, layout.anchor(kBar));
    ASSERT_GE(bar, 0);
    EXPECT_EQ(measurement(measured.objects[static_cast<size_t>(bar)], "intensity.0.mean"), 150.0);
}

TEST(RefineObjects, EmptyChainRemovesSelectedObject) {
    std::vector<Shape> shapes(2);
    shapes[0].discs = {{20, 20, 8}};
    shapes[1].discs = {{60, 20, 8}};
    const Layout layout(90, 45, std::move(shapes));
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource junk = layout.selection({1});
    const Tagged refined =
        run(layout, defaults().addAction(RefineAction().select("junk")), {{"raw", &raw}, {"junk", &junk}});
    ASSERT_EQ(refined.objects.size(), 1u);
    EXPECT_GE(objectAnchoredAt(refined.objects, layout.anchor(0)), 0);
}

TEST(RefineObjects, ChainSplitsATwoDiscClump) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource clumps = layout.selection({kClump});
    const RefineObjectsParameters parameters = defaults().addAction(splitAction("clumps"));
    const Tagged refined = run(layout, parameters, {{"raw", &raw}, {"clumps", &clumps}});
    // The other three unchanged, the clump in two.
    ASSERT_EQ(refined.objects.size(), 5u);
    EXPECT_GE(objectAnchoredAt(refined.objects, layout.anchor(kClump)), 0)
        << "the clump's first pixel is the first of a piece, which is anchored there";
    std::vector<double> pieces;
    for (size_t i = 0; i < refined.objects.size(); ++i) {
        if (refined.provenance[i] == layout.anchor(kClump)) {
            pieces.push_back(measurement(refined.objects[i], "area"));
            EXPECT_EQ(refined.objects[i].geometry().ringCount(), 1);
        }
    }
    ASSERT_EQ(pieces.size(), 2u);
    // Each disc's share of the clump: the pixels nearer its centre, ties halved.
    const std::vector<Disc>& discs = layout.shape(kClump).discs;
    double nearer[2] = {0.0, 0.0};
    for (int64_t y = 0; y < 100; ++y) {
        for (int64_t x = 0; x < 160; ++x) {
            if (layout.shapeAt(x, y) != kClump) {
                continue;
            }
            const int64_t d0 = discs[0].squaredDistance(x, y);
            const int64_t d1 = discs[1].squaredDistance(x, y);
            nearer[0] += d0 < d1 ? 1.0 : d0 == d1 ? 0.5 : 0.0;
            nearer[1] += d1 < d0 ? 1.0 : d0 == d1 ? 0.5 : 0.0;
        }
    }
    std::sort(pieces.begin(), pieces.end());
    std::sort(std::begin(nearer), std::end(nearer));
    for (size_t k = 0; k < 2; ++k) {
        EXPECT_NEAR(pieces[k], nearer[k], 0.05 * nearer[k]) << k;
    }
    EXPECT_EQ(pieces[0] + pieces[1], nearer[0] + nearer[1]);
    // Pieces cut by seams are assembled under their first pixel's key.
    ts::expectSameObjects(refined.objects, run(layout, parameters, {{"raw", &raw}, {"clumps", &clumps}}, 64).objects,
                          "64-pixel tiles");
}

TEST(RefineObjects, ChainLabellingNothingRemoves) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource selected = layout.selection({kSingle});
    const Tagged refined =
        run(layout, defaults().addAction(thresholdAction("selected", 1000.0)), {{"raw", &raw}, {"selected", &selected}});
    ASSERT_EQ(refined.objects.size(), 3u);
    for (size_t i = 0; i < refined.objects.size(); ++i) {
        EXPECT_NE(refined.provenance[i], layout.anchor(kSingle));
    }
}

TEST(RefineObjects, ChainLabellingPartReplaces) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource selected = layout.selection({kSingle});
    // Above 180: the pixels whose squared distance from the centre is below 20.
    const Tagged refined =
        run(layout, defaults().addAction(thresholdAction("selected", 180.0)), {{"raw", &raw}, {"selected", &selected}});
    ASSERT_EQ(refined.objects.size(), 4u);
    int64_t core = 0;
    for (int64_t dy = -5; dy <= 5; ++dy) {
        for (int64_t dx = -5; dx <= 5; ++dx) {
            core += dx * dx + dy * dy < 20 ? 1 : 0;
        }
    }
    EXPECT_LT(objectAnchoredAt(refined.objects, layout.anchor(kSingle)), 0) << "the disc itself is replaced";
    int32_t found = 0;
    for (size_t i = 0; i < refined.objects.size(); ++i) {
        if (refined.provenance[i] == layout.anchor(kSingle)) {
            ++found;
            EXPECT_EQ(measurement(refined.objects[i], "area"), static_cast<double>(core));
            // Its first pixel, (29, 26) on the top row of the core.
            const Point64 a = refined.objects[i].geometry().anchor();
            EXPECT_EQ(a.x, 29);
            EXPECT_EQ(a.y, 26);
        }
    }
    EXPECT_EQ(found, 1);
}

TEST(RefineObjects, FirstMatchingActionWins) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource junk = layout.selection({kClump});
    ts::AnchorSource clumps = layout.selection({kClump});
    const Rasters rasters{{"raw", &raw}, {"junk", &junk}, {"clumps", &clumps}};
    const Tagged split =
        run(layout, defaults().addAction(splitAction("clumps")).addAction(RefineAction().select("junk")), rasters);
    EXPECT_EQ(split.objects.size(), 5u) << "split, then never removed";
    const Tagged removed =
        run(layout, defaults().addAction(RefineAction().select("junk")).addAction(splitAction("clumps")), rasters);
    EXPECT_EQ(removed.objects.size(), 3u) << "removed, never split";
    for (size_t i = 0; i < removed.objects.size(); ++i) {
        EXPECT_NE(removed.provenance[i], layout.anchor(kClump));
    }
}

TEST(RefineObjects, OversizePolicies) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    // The bar is selected for removal, but oversize: the policy decides.
    ts::AnchorSource junk = layout.selection({kBar});
    const Rasters rasters{{"raw", &raw}, {"junk", &junk}};
    const RefineObjectsParameters removeBar = defaults().addAction(RefineAction().select("junk"));

    const Tagged kept = run(layout, RefineObjectsParameters(removeBar).oversizeObjects(OversizeObjects::Keep), rasters);
    ASSERT_EQ(kept.objects.size(), 4u);
    const int32_t bar = objectAnchoredAt(kept.objects, layout.anchor(kBar));
    ASSERT_GE(bar, 0);
    EXPECT_EQ(measurement(kept.objects[static_cast<size_t>(bar)], "area"), static_cast<double>(kBarArea));
    EXPECT_EQ(kept.provenance[static_cast<size_t>(bar)], layout.anchor(kBar));

    const Tagged dropped =
        run(layout, RefineObjectsParameters(defaults()).oversizeObjects(OversizeObjects::Drop), rasters);
    ASSERT_EQ(dropped.objects.size(), 3u);
    EXPECT_LT(objectAnchoredAt(dropped.objects, layout.anchor(kBar)), 0);

    const std::string message = failureOf(
        [&] { run(layout, RefineObjectsParameters(defaults()).oversizeObjects(OversizeObjects::Fail), rasters); });
    EXPECT_TRUE(contains(message, kName)) << message;
    EXPECT_TRUE(contains(message, "(10, 82)")) << message;
    EXPECT_TRUE(contains(message, "80 x 6")) << message;
    EXPECT_TRUE(contains(message, "maximumObjectSizePx")) << message;

    // A larger size takes the bar in: it is then removed by its action.
    EXPECT_EQ(run(layout, RefineObjectsParameters(removeBar).maximumObjectSizePx(80), rasters).objects.size(), 3u);
}

TEST(RefineObjects, ValidationRefusals) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    const RefineObjectsParameters selectJunk = defaults().addAction(RefineAction().select("junk"));

    // A selection nothing is bound under.
    std::string message = failureOf([&] { run(layout, selectJunk, {{"raw", &raw}}); });
    EXPECT_TRUE(contains(message, kName) && contains(message, "action 0") && contains(message, "'junk'")) << message;

    // A selection that is not one Int64 plane.
    ts::AnchorSource narrow = layout.selection({kSingle}, DataType::UInt16);
    message = failureOf([&] { run(layout, selectJunk, {{"raw", &raw}, {"junk", &narrow}}); });
    EXPECT_TRUE(contains(message, "'junk'") && contains(message, "Int64")) << message;

    // The raw binding missing, with tagging off so validation does not ask for its layer.
    ts::AnchorSource junk = layout.selection({kSingle});
    message = failureOf([&] { run(layout, RefineObjectsParameters(selectJunk).derivedFromEdges(false), {{"junk", &junk}}); });
    EXPECT_TRUE(contains(message, "auxiliaryName") && contains(message, "'raw'")) << message;

    // A selection drawn from another layer than the raw objects.
    message = failureOf([&] {
        const Configuration config =
            ConfigurationBuilder().tileSize(256, 256).tileSizeFromSlide(false).workerCount(1).build();
        Pipeline pipeline(layout.scene(), config, specOf(selectJunk));
        pipeline.bindLayer("objects", ts::objectsLayer());
        pipeline.auxiliaryRaster("raw", &raw, LayerId(2));
        pipeline.auxiliaryRaster("junk", &junk, LayerId(3));
        struct Discard : ObjectSink {
            void emit(const ObjectRecord&) override {}
            void flush() override {}
            int64_t emittedCount() const override { return 0; }
        } sink;
        pipeline.runInto(sink, nullptr, CancellationToken());
    });
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "'junk'") && contains(message, "layer")) << message;

    // The same rasters on one layer run.
    EXPECT_EQ(run(layout, selectJunk, {{"raw", &raw}, {"junk", &junk}}).objects.size(), 3u);
}

TEST(RefineObjects, ProvenanceTagIsTheRawAnchor) {
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource clumps = layout.selection({kClump});
    const Rasters rasters{{"raw", &raw}, {"clumps", &clumps}};
    const Tagged tagged = run(layout, defaults().addAction(splitAction("clumps")), rasters);
    ASSERT_EQ(tagged.objects.size(), 5u);
    std::vector<int64_t> want;
    for (int32_t s = 0; s < 4; ++s) {
        want.push_back(layout.anchor(s));
    }
    want.push_back(layout.anchor(kClump));
    std::vector<int64_t> got = tagged.provenance;
    std::sort(want.begin(), want.end());
    std::sort(got.begin(), got.end());
    EXPECT_EQ(got, want) << "every object tagged with its raw object's anchor, the clump's two pieces with the clump's";
    // Each object's tag is the anchor of the raw object under its own anchor pixel.
    for (size_t i = 0; i < tagged.objects.size(); ++i) {
        const Point64 a = tagged.objects[i].geometry().anchor();
        EXPECT_EQ(tagged.provenance[i], layout.anchorAt(a.x, a.y)) << i;
    }
    // The same at 64-pixel tiles, where the pieces are merged from fragments.
    const Tagged tiled = run(layout, defaults().addAction(splitAction("clumps")), rasters, 64);
    ts::expectSameObjects(tagged.objects, tiled.objects, "64-pixel tiles");
    EXPECT_EQ(tiled.provenance, tagged.provenance);

    // Without derived-from edges nothing is tagged.
    const Tagged untagged = run(layout, defaults().addAction(splitAction("clumps")).derivedFromEdges(false), rasters);
    ts::expectSameObjects(tagged.objects, untagged.objects, "untagged");
    for (const int64_t provenance : untagged.provenance) {
        EXPECT_EQ(provenance, -1);
    }
}

TEST(RefinePieces, SmallPieceJoinsTheLongestBoundaryNeighbour) {
    // Piece 3 shares 5 pixel edges with piece 1 and 3 with piece 2.
    Grid grid = gridOf({"111222", "113322", "113322", "111122"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 5), 2);
    EXPECT_EQ(grid.labels, gridOf({"111222", "111122", "111122", "111122"}).labels);

    // Piece 3 shares 2 edges with each: it joins piece 2, whose first pixel is
    // earlier, though its label is higher; the pieces are then numbered in the
    // order their first pixel is met.
    grid = gridOf({"22311", "22311"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 3), 2);
    EXPECT_EQ(grid.labels, gridOf({"11122", "11122"}).labels);

    // Nothing below the minimum: only renumbered.
    grid = gridOf({"22311", "22311"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 2), 3);
    EXPECT_EQ(grid.labels, gridOf({"11233", "11233"}).labels);

    // The smallest goes first: piece 4 (one pixel) joins piece 3, which then
    // has 3 pixels and is no longer below the minimum of 3.
    grid = gridOf({"111134", "111133", "222222"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 3), 3);
    EXPECT_EQ(grid.labels, gridOf({"111122", "111122", "333333"}).labels);
}

TEST(RefinePieces, IsolatedSmallPieceStays) {
    // Piece 2 touches no other piece: it stays, however small.
    Grid grid = gridOf({"11100", "11102"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 5), 2);
    EXPECT_EQ(grid.labels, gridOf({"11100", "11102"}).labels);

    // Two small pieces touching only each other join, and the result stays.
    grid = gridOf({"120", "000"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 5), 1);
    EXPECT_EQ(grid.labels, gridOf({"110", "000"}).labels);

    // No piece at all.
    grid = gridOf({"000"});
    EXPECT_EQ(detail::absorbSmallPieces(grid.labels.data(), grid.width, grid.height, 5), 0);
}

TEST(RefinePieces, NeckTestAcceptsThinNeckRejectsWideCut) {
    // Two discs of radius 9 joined by a neck 2 pixels high, cut in the neck:
    // a cut of 2 pixels against discs 2 x 9.06 wide, a ratio of 0.11.
    {
        const int64_t width = 50;
        const int64_t height = 21;
        std::vector<bool> mask(static_cast<size_t>(width * height), false);
        std::vector<int32_t> pieces(mask.size(), 0);
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const bool inside = Disc{10, 10, 9}.contains(x, y) || Disc{39, 10, 9}.contains(x, y) ||
                                    (y >= 10 && y <= 11 && x >= 19 && x <= 30);
                mask[static_cast<size_t>(y * width + x)] = inside;
                pieces[static_cast<size_t>(y * width + x)] = inside ? (x <= 24 ? 1 : 2) : 0;
            }
        }
        const std::vector<float> distance = bruteDistance(mask, width, height);
        EXPECT_TRUE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 0.85));
        EXPECT_TRUE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 0.12));
        EXPECT_FALSE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 0.1));
    }
    // One disc of radius 9 cut through its centre: a cut of 17 pixels on each
    // side against the narrower half's width of 2 x 8.06, a ratio of 1.05.
    {
        const int64_t width = 21;
        const int64_t height = 21;
        std::vector<bool> mask(static_cast<size_t>(width * height), false);
        std::vector<int32_t> pieces(mask.size(), 0);
        std::vector<int32_t> whole(mask.size(), 0);
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const bool inside = Disc{10, 10, 9}.contains(x, y);
                mask[static_cast<size_t>(y * width + x)] = inside;
                pieces[static_cast<size_t>(y * width + x)] = inside ? (x <= 10 ? 1 : 2) : 0;
                whole[static_cast<size_t>(y * width + x)] = inside ? 1 : 0;
            }
        }
        const std::vector<float> distance = bruteDistance(mask, width, height);
        EXPECT_FALSE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 0.85));
        EXPECT_FALSE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 0.99));
        // A ratio of 1 accepts every split.
        EXPECT_TRUE(detail::neckTestPasses(pieces.data(), distance.data(), width, height, 1.0));
        // One piece always passes.
        EXPECT_TRUE(detail::neckTestPasses(whole.data(), distance.data(), width, height, 0.0));
    }
    // Two pieces that do not touch: no cut, which passes.
    {
        const Grid grid = gridOf({"11022"});
        const std::vector<float> distance(5, 0.5f);
        EXPECT_TRUE(detail::neckTestPasses(grid.labels.data(), distance.data(), grid.width, grid.height, 0.0));
    }
    // Three pieces, every piece 2 x 2.5 wide: each adjacent pair is tested on its
    // own cut. Pieces 1 and 2 share a cut of 4, 1 and 3 of 2, 2 and 3 of 1.
    {
        const Grid grid = gridOf({"11113", "11113", "22223"});
        const std::vector<float> distance(grid.labels.size(), 2.5f);
        EXPECT_TRUE(detail::neckTestPasses(grid.labels.data(), distance.data(), grid.width, grid.height, 0.999));
        EXPECT_FALSE(detail::neckTestPasses(grid.labels.data(), distance.data(), grid.width, grid.height, 0.75))
            << "the pair of pieces 1 and 2 fails, though the others pass";
        EXPECT_TRUE(detail::neckTestPasses(gridOf({"11113", "11113", "00003"}).labels.data(), distance.data(),
                                           grid.width, grid.height, 0.5));
    }
}

TEST(RefineObjects, NeckTestKeepsASingleDiscWhole) {
    // A disc with two bright centres 3 pixels apart, its samples falling from
    // each centre without a plateau (radius 7): a watershed of its
    // intensity gives two basins, cut across the middle.
    std::vector<Shape> shapes(1);
    shapes[0].discs = {{30, 30, 7}, {33, 30, 7}};
    const Layout layout(70, 60, std::move(shapes));
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource discs = layout.selection({0});
    const Rasters rasters{{"raw", &raw}, {"discs", &discs}};
    const auto basins = [](double ratio) {
        return RefineAction()
            .select("discs")
            .addOperation("segment.watershed", OperationParameters().setInt("minimumMarkerDistancePx", 2))
            .maximumNeckRatio(ratio);
    };
    int64_t area = 0;
    for (int64_t y = 0; y < 60; ++y) {
        for (int64_t x = 0; x < 70; ++x) {
            area += layout.shapeAt(x, y) == 0 ? 1 : 0;
        }
    }

    // Every split accepted: two pieces.
    const Tagged split = run(layout, defaults().addAction(basins(1.0)), rasters);
    ASSERT_EQ(split.objects.size(), 2u);

    // The cut is as long as the halves are wide: the disc is kept whole, as
    // unrefined.
    const Tagged kept = run(layout, defaults().addAction(basins(0.85)), rasters);
    ASSERT_EQ(kept.objects.size(), 1u);
    EXPECT_EQ(objectAnchoredAt(kept.objects, layout.anchor(0)), 0);
    EXPECT_EQ(kept.provenance[0], layout.anchor(0));
    EXPECT_EQ(measurement(kept.objects[0], "area"), static_cast<double>(area));
    ts::expectSameObjects(run(layout, defaults(), rasters).objects, kept.objects, "kept whole");
    ts::expectSameObjects(kept.objects, run(layout, defaults().addAction(basins(0.85)), rasters, 32).objects,
                          "32-pixel tiles");
}

TEST(RefineObjects, MinimumPieceAreaAbsorbsSlivers) {
    // The clump with a 3 x 3 knob on its right disc: the distance transform
    // has a peak of its own there, which the watershed makes a third basin.
    std::vector<Shape> shapes(1);
    shapes[0].discs = {{80, 40, 12}, {98, 40, 12}};
    shapes[0].rects = {{111, 39, 3, 3}};
    const Layout layout(160, 100, std::move(shapes));
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource clumps = layout.selection({0});
    const Rasters rasters{{"raw", &raw}, {"clumps", &clumps}};
    int64_t area = 0;
    for (int64_t y = 0; y < 100; ++y) {
        for (int64_t x = 0; x < 160; ++x) {
            area += layout.shapeAt(x, y) == 0 ? 1 : 0;
        }
    }
    const auto areas = [](const Tagged& refined) {
        std::vector<double> result;
        for (const ObjectRecord& object : refined.objects) {
            result.push_back(measurement(object, "area"));
        }
        std::sort(result.begin(), result.end());
        return result;
    };

    const Tagged slivered = run(layout, defaults().addAction(splitAction("clumps")), rasters);
    ASSERT_EQ(slivered.objects.size(), 3u);
    const std::vector<double> before = areas(slivered);
    EXPECT_LT(before[0], 30.0);

    const RefineObjectsParameters absorbing = defaults().addAction(splitAction("clumps").minimumPieceAreaPx(30));
    const Tagged absorbed = run(layout, absorbing, rasters);
    ASSERT_EQ(absorbed.objects.size(), 2u);
    const std::vector<double> after = areas(absorbed);
    EXPECT_EQ(after[0] + after[1], static_cast<double>(area));
    // The sliver joined one disc's piece; the other is as it was.
    std::vector<double> intoFirst{before[2], before[0] + before[1]};
    std::vector<double> intoSecond{before[1], before[0] + before[2]};
    std::sort(intoFirst.begin(), intoFirst.end());
    std::sort(intoSecond.begin(), intoSecond.end());
    EXPECT_TRUE(after == intoFirst || after == intoSecond) << after[0] << ", " << after[1];
    for (const int64_t provenance : absorbed.provenance) {
        EXPECT_EQ(provenance, layout.anchor(0));
    }
    ts::expectSameObjects(absorbed.objects, run(layout, absorbing, rasters, 64).objects, "64-pixel tiles");
}
