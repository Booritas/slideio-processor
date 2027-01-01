// Requirements: UR-SEG-11, UR-SEG-18, UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-QA-2
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <algorithm/support/layout.hpp>
#include <detail/refine_merge.hpp>
#include <detail/refine_pieces.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>
#include <pipeline/test_support/test_operations.hpp>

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

using ts::Disc;
using ts::Layout;
using ts::Shape;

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
    std::vector<int64_t> joinKeys; // 0 for an object that left whole
    ts::RefinementCounts counts;   // what the run counted
    std::vector<std::vector<int64_t>> provenanceLists; // every tag of each object, ascending
};

// Expects @p run's counts to be @p removed, @p keptWhole and @p oversize.
void expectCounts(const Tagged& run, int64_t removed, int64_t keptWhole, int64_t oversize,
                  const std::string& label = "") {
    EXPECT_EQ(run.counts.removed, removed) << label;
    EXPECT_EQ(run.counts.keptWhole, keptWhole) << label;
    EXPECT_EQ(run.counts.oversize, oversize) << label;
}

// Expects @p run to have counted @p merged raw objects as disappeared into groups.
void expectMerged(const Tagged& run, int64_t merged, const std::string& label = "") {
    EXPECT_EQ(run.counts.merged, merged) << label;
}

Tagged run(const Layout& layout, const RefineObjectsParameters& parameters, const Rasters& rasters,
           int32_t tileSize = 256) {
    Tagged result;
    result.objects = ts::runWithRasters(layout.scene(), specOf(parameters), tileSize, rasters, 4, &result.provenance,
                                        &result.joinKeys, &result.counts, nullptr, &result.provenanceLists);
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
    const std::string planes = failureOf([&plain] { plain->outputPlaneCount(4); });
    EXPECT_TRUE(contains(planes, "one to three planes") && contains(planes, "has 4")) << planes;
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

// A double the shortest round-trip text spells with 17 significant digits comes
// back bit for bit from the actions text, as an action's own key and as a chain
// parameter: the text is parsed at full precision, as the chain's JSON is.
TEST(RefineObjects, ActionsTextKeepsEveryDoubleBit) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const double value = 0.9999999999999999;  // the double below 1.0; "0.9999999999999999" is its shortest text
    ASSERT_NE(value, 1.0);
    const OperationPtr op =
        makeRefineObjects(defaults().addAction(thresholdAction("clumps", value).maximumNeckRatio(value)));
    const std::string text = jsonOf(op->parameters());
    EXPECT_TRUE(contains(text, "0.9999999999999999")) << text;
    EXPECT_FALSE(contains(text, "\\\"value\\\":1")) << text;
    const OperationPtr again = catalog.create(kName, op->parameters());
    EXPECT_EQ(jsonOf(again->parameters()), text);
}

// A chain refused for every input is reported by what is wrong with the chain
// itself when that is the fault, and otherwise as fitting no input.
TEST(RefineObjects, RefusedChainNamesTheRealFault) {
    ts::registerTestOperations();
    const auto refusal = [](const char* actions) {
        return failureOf([&] {
            OperationCatalog::instance().create(kName,
                                                OperationParameters().setString("auxiliaryName", "raw").setString("actions", actions));
        });
    };
    // test.threePlanes refuses one plane, but the chain does not end in a segmenter
    // for any plane count: that is the fault to report.
    std::string message = refusal(
        "[{\"select\":\"a\",\"operations\":[{\"name\":\"test.threePlanes\",\"parameters\":{}},"
        "{\"name\":\"pixel.threshold_fixed\",\"parameters\":{\"value\":100}}]}]");
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "must end")) << message;
    EXPECT_FALSE(contains(message, "three planes")) << message;
    // pixel.threshold_fixed writes Byte and test.floatOnly reads only Float32: no
    // input type or plane count fits, and the message says so.
    message = refusal(
        "[{\"select\":\"a\",\"operations\":[{\"name\":\"pixel.threshold_fixed\",\"parameters\":{\"value\":100}},"
        "{\"name\":\"test.floatOnly\",\"parameters\":{}},"
        "{\"name\":\"segment.connected_components\",\"parameters\":{}}]}]");
    EXPECT_TRUE(contains(message, "action 0") && contains(message, "no input")) << message;
    EXPECT_TRUE(contains(message, "test.floatOnly") && contains(message, "Byte")) << message;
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
    expectCounts(refined, 1, 0, 0);
    expectMerged(refined, 0);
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
    expectCounts(refined, 1, 0, 1); // the layout's bar is oversize
    expectMerged(refined, 0);
}

TEST(RefineObjects, OversizeCountFollowsTheExactRoi) {
    // Level 1 of a 400 x 120 scene is 320 x 96: 1.25 level-0 pixels per level
    // pixel, so level row 41 spans level-0 rows 51 and 52. The bar (80 wide,
    // the size 64) has its first pixel at (100, 41), its raw anchor at
    // (125, 51). A ROI from row 52 maps outward to level row 41, so the tile's
    // mask admits the anchor's pixel, but the ROI itself holds no object
    // anchored on row 51: the run drops the bar and does not count it either.
    // From row 51 it keeps and counts it.
    Shape bar;
    bar.rects = {{100, 41, 80, 6}};
    const Layout layout(320, 96, {bar});
    ASSERT_EQ(layout.anchor(0), ts::packedPixel(100, 41));
    const int64_t anchor0 = ts::packedPixel(125, 51);
    ts::AnchorSource raw([layout, anchor0](int64_t x, int64_t y) -> int64_t {
        return layout.shapeAt(x, y) < 0 ? -1 : anchor0;
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene({{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    const auto runFrom = [&](int64_t roiTop) {
        PipelineSpec spec = specOf(defaults());
        spec.analysisLevel(1);
        spec.restrictTo(Rect64{0, roiTop, 400, 120 - roiTop});
        Tagged result;
        result.objects = ts::runWithRasters(scene, spec, 512, {{"raw", &raw}}, 4, &result.provenance,
                                            &result.joinKeys, &result.counts);
        return result;
    };
    const Tagged inside = runFrom(51);
    EXPECT_EQ(inside.objects.size(), 1u);
    expectCounts(inside, 0, 0, 1, "ROI from row 51");
    expectMerged(inside, 0);
    const Tagged outside = runFrom(52);
    EXPECT_TRUE(outside.objects.empty());
    expectCounts(outside, 0, 0, 0, "ROI from row 52");
    expectMerged(outside, 0);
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
    expectCounts(kept, 0, 0, 1, "Keep");
    expectMerged(kept, 0);

    const Tagged dropped =
        run(layout, RefineObjectsParameters(defaults()).oversizeObjects(OversizeObjects::Drop), rasters);
    ASSERT_EQ(dropped.objects.size(), 3u);
    EXPECT_LT(objectAnchoredAt(dropped.objects, layout.anchor(kBar)), 0);
    expectCounts(dropped, 0, 0, 1, "Drop");
    expectMerged(dropped, 0);

    const std::string message = failureOf(
        [&] { run(layout, RefineObjectsParameters(defaults()).oversizeObjects(OversizeObjects::Fail), rasters); });
    EXPECT_TRUE(contains(message, kName)) << message;
    EXPECT_TRUE(contains(message, "(10, 82)")) << message;
    EXPECT_TRUE(contains(message, "80 x 6")) << message;
    EXPECT_TRUE(contains(message, "maximumObjectSizePx")) << message;

    // A larger size takes the bar in: it is then removed by its action.
    const Tagged taken = run(layout, RefineObjectsParameters(removeBar).maximumObjectSizePx(80), rasters);
    EXPECT_EQ(taken.objects.size(), 3u);
    expectCounts(taken, 1, 0, 0, "taken in");
    expectMerged(taken, 0);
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

TEST(RefineObjects, MergeKeysRoundTripByNameAndTyped) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const auto actionsOf = [](const OperationPtr& op) {
        return std::string(op->parameters().getString("actions", ""));
    };
    const auto expectRoundTrip = [&catalog](const OperationPtr& op) {
        const OperationPtr again = catalog.create(kName, op->parameters());
        EXPECT_EQ(jsonOf(again->parameters()), jsonOf(op->parameters()));
        EXPECT_EQ(again->halo().left, op->halo().left);
    };

    // Both keys, typed: written after the neck ratio, and created again by name.
    const OperationPtr both = makeRefineObjects(
        defaults().addAction(RefineAction().select("a").mergeDistancePx(3).minimumBridgeIntensityFraction(0.5)));
    EXPECT_TRUE(contains(actionsOf(both),
                         "\"maximumNeckRatio\":1.0,\"mergeDistancePx\":3,\"minimumBridgeIntensityFraction\":0.5}"))
        << actionsOf(both);
    expectRoundTrip(both);
    // S + 2 D + 4, no chain.
    EXPECT_EQ(both->halo().left, 64 + 2 * 3 + 4);
    EXPECT_EQ(both->halo().bottom, 64 + 2 * 3 + 4);

    // Without the merge keys, and with the distance that spells none, neither is written.
    const OperationPtr plain = makeRefineObjects(defaults().addAction(RefineAction().select("a")));
    const OperationPtr none = makeRefineObjects(
        defaults().addAction(RefineAction().select("a").mergeDistancePx(-1).minimumBridgeIntensityFraction(0.0)));
    EXPECT_EQ(actionsOf(plain),
              "[{\"select\":\"a\",\"operations\":[],\"minimumPieceAreaPx\":0,\"maximumNeckRatio\":1.0}]");
    EXPECT_EQ(actionsOf(none), actionsOf(plain));
    EXPECT_EQ(plain->halo().left, 64);
    EXPECT_EQ(none->halo().left, 64);
    const auto byName = [&catalog](const char* actions) {
        return catalog.create(kName,
                              OperationParameters().setString("auxiliaryName", "raw").setString("actions", actions));
    };
    EXPECT_EQ(jsonOf(byName("[{\"select\":\"a\",\"mergeDistancePx\":-1}]")->parameters()), jsonOf(plain->parameters()));

    // Touching objects only: the distance 0 is written, a fraction of 0 is not.
    const OperationPtr touching = byName("[{\"select\":\"a\",\"mergeDistancePx\":0,\"minimumBridgeIntensityFraction\":0}]");
    EXPECT_TRUE(contains(actionsOf(touching), "\"mergeDistancePx\":0}")) << actionsOf(touching);
    EXPECT_FALSE(contains(actionsOf(touching), "minimumBridgeIntensityFraction")) << actionsOf(touching);
    EXPECT_EQ(touching->halo().left, 64 + 4);
    expectRoundTrip(touching);

    // The largest distance over the merging actions, and the largest chain halo
    // (the distance transform's 16 and the watershed's 2 * 32 + 1).
    const OperationPtr chained = makeRefineObjects(defaults()
                                                       .addAction(RefineAction().select("a").mergeDistancePx(1))
                                                       .addAction(splitAction("b"))
                                                       .addAction(RefineAction().select("c").mergeDistancePx(3)));
    EXPECT_EQ(chained->halo().left, 64 + 2 * 3 + 4 + 16 + 65);
    expectRoundTrip(chained);
}

TEST(RefineObjects, MergeKeyRefusals) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const auto byName = [&catalog](const std::string& keys) {
        const std::string actions = "[{\"select\":\"a\"},{\"select\":\"b\"," + keys + "}]";
        return failureOf([&] {
            catalog.create(kName, OperationParameters()
                                      .setString("auxiliaryName", "raw")
                                      .setString("actions", actions.c_str()));
        });
    };
    const auto typed = [](const RefineAction& action) {
        return failureOf([&] {
            makeRefineObjects(defaults().addAction(RefineAction().select("a")).addAction(action));
        });
    };
    const auto expectRefusal = [](const std::string& message, const std::string& problem) {
        EXPECT_TRUE(contains(message, "parameter 'actions': action 1: " + problem)) << message;
    };
    const RefineAction b = RefineAction().select("b");

    const std::string distance = "key 'mergeDistancePx' must be from -1 to maximumObjectSizePx (64)";
    expectRefusal(byName("\"mergeDistancePx\":-2"), distance);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(-2)), distance);
    expectRefusal(byName("\"mergeDistancePx\":65"), distance);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(65)), distance);
    // 2^32 + 3, which narrowed to int32 would read as 3.
    expectRefusal(byName("\"mergeDistancePx\":4294967299"), distance);
    EXPECT_EQ(byName("\"mergeDistancePx\":64"), "");
    EXPECT_EQ(typed(RefineAction(b).mergeDistancePx(64)), "");

    const std::string range = "key 'minimumBridgeIntensityFraction' must be from 0 to 1";
    expectRefusal(byName("\"mergeDistancePx\":3,\"minimumBridgeIntensityFraction\":1.5"), range);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(3).minimumBridgeIntensityFraction(1.5)), range);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(3).minimumBridgeIntensityFraction(-0.1)), range);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(3).minimumBridgeIntensityFraction(
                      std::numeric_limits<double>::quiet_NaN())),
                  range);

    const std::string needs = "key 'minimumBridgeIntensityFraction' needs 'mergeDistancePx' of at least 1";
    expectRefusal(byName("\"minimumBridgeIntensityFraction\":0.5"), needs);
    expectRefusal(typed(RefineAction(b).minimumBridgeIntensityFraction(0.5)), needs);
    expectRefusal(byName("\"mergeDistancePx\":0,\"minimumBridgeIntensityFraction\":0.5"), needs);
    expectRefusal(typed(RefineAction(b).mergeDistancePx(0).minimumBridgeIntensityFraction(0.5)), needs);

    // Wrong JSON types.
    expectRefusal(byName("\"mergeDistancePx\":1.5"), "key 'mergeDistancePx' is not an integer");
    expectRefusal(byName("\"mergeDistancePx\":\"3\""), "key 'mergeDistancePx' is not an integer");
    expectRefusal(byName("\"mergeDistancePx\":3,\"minimumBridgeIntensityFraction\":true"),
                  "key 'minimumBridgeIntensityFraction' is not a number");
}

namespace {

// Discs of radius 8 at (40, 40) and (57 + gap, 40), so that gap background
// pixels lie between them on row 40, and a third, far disc.
Layout pairLayout(int64_t gap) {
    std::vector<Shape> shapes(3);
    shapes[0].discs = {{40, 40, 8}};
    shapes[1].discs = {{57 + gap, 40, 8}};
    shapes[2].discs = {{120, 40, 8}};
    return Layout(160, 80, std::move(shapes));
}

// Two 6 x 6 squares meeting at one corner.
Layout cornerLayout() {
    std::vector<Shape> shapes(2);
    shapes[0].rects = {{20, 20, 6, 6}};
    shapes[1].rects = {{26, 26, 6, 6}};
    return Layout(60, 60, std::move(shapes));
}

// The clump of standardLayout() as two touching raw objects: object 0 the left
// disc whole, object 1 what it leaves of the right one, spelt as one rectangle
// a row so that the two shapes do not overlap.
Layout clumpLayout() {
    const Disc left{80, 40, 12};
    const Disc right{98, 40, 12};
    std::vector<Shape> shapes(2);
    shapes[0].discs = {left};
    for (int64_t y = right.cy - right.r; y <= right.cy + right.r; ++y) {
        int64_t first = right.cx - right.r;
        while (!right.contains(first, y) || left.contains(first, y)) {
            ++first;
        }
        int64_t last = right.cx + right.r;
        while (!right.contains(last, y)) {
            --last;
        }
        shapes[1].rects.push_back(Rect64{first, y, last - first + 1, 1});
    }
    return Layout(160, 80, std::move(shapes));
}

// The pixels of a layout's shape.
int64_t areaOf(const Layout& layout, int32_t shape) {
    int64_t area = 0;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            area += layout.shapeAt(x, y) == shape ? 1 : 0;
        }
    }
    return area;
}

// The bridge between shapes @p x and @p y at merge distance @p d, by the kernel
// (proven in test_refine_merge.cpp) on the whole level: 1 per pixel of it, 0 elsewhere.
std::vector<int32_t> bridgeOf(const Layout& layout, int32_t x, int32_t y, int64_t d) {
    std::vector<int32_t> objects;
    for (int64_t py = 0; py < layout.height(); ++py) {
        for (int64_t px = 0; px < layout.width(); ++px) {
            objects.push_back(layout.shapeAt(px, py));
        }
    }
    std::vector<int64_t> anchors;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        anchors.push_back(layout.anchor(s));
    }
    const int64_t width = layout.width();
    const int64_t height = layout.height();
    const detail::ObjectMap map{objects.data(), width, height, anchors.data(), [width, height](int64_t px, int64_t py) {
                                    return px >= 0 && py >= 0 && px < width && py < height;
                                }};
    const detail::NearestPair nearest = detail::nearestPair(map, x, layout.box(x), y, layout.box(y));
    const std::vector<Point64> path = detail::fourConnectedPath(nearest.a, nearest.b);
    std::vector<int32_t> bridge(objects.size(), 0);
    EXPECT_EQ(detail::markBridge(map, x, layout.box(x), y, layout.box(y), nearest, path, d, 1, bridge),
              detail::Reach::Known);
    return bridge;
}

// The pixels of that bridge.
int64_t bridgeArea(const Layout& layout, int32_t x, int32_t y, int64_t d) {
    const std::vector<int32_t> bridge = bridgeOf(layout, x, y, d);
    return std::count(bridge.begin(), bridge.end(), 1);
}

// The anchors of @p shapes, ascending.
std::vector<int64_t> anchorsOf(const Layout& layout, const std::vector<int32_t>& shapes) {
    std::vector<int64_t> anchors;
    for (const int32_t s : shapes) {
        anchors.push_back(layout.anchor(s));
    }
    std::sort(anchors.begin(), anchors.end());
    return anchors;
}

// The index of the one object holding pixel (x, y), or -1.
int32_t objectHolding(const Tagged& run, int64_t x, int64_t y) {
    int32_t found = -1;
    for (size_t i = 0; i < run.objects.size(); ++i) {
        if (run.objects[i].geometry().contains(Point64{x, y})) {
            EXPECT_EQ(found, -1) << "two objects hold (" << x << ", " << y << ")";
            found = static_cast<int32_t>(i);
        }
    }
    return found;
}

int32_t outerRings(const ObjectRecord& object) {
    int32_t outer = 0;
    for (int32_t r = 0; r < object.geometry().ringCount(); ++r) {
        outer += object.geometry().ringIsHole(r) ? 0 : 1;
    }
    return outer;
}

// Expects the object holding pixel (x, y) to be one connected region of @p area
// pixels tagged with the anchors of @p shapes.
void expectObjectAt(const Tagged& run, const Layout& layout, int64_t x, int64_t y, int64_t area,
                    const std::vector<int32_t>& shapes, const std::string& label = "") {
    const int32_t i = objectHolding(run, x, y);
    ASSERT_GE(i, 0) << label << ": nothing at (" << x << ", " << y << ")";
    const auto at = static_cast<size_t>(i);
    EXPECT_EQ(measurement(run.objects[at], "area"), static_cast<double>(area)) << label;
    EXPECT_EQ(outerRings(run.objects[at]), 1) << label;
    EXPECT_EQ(run.provenanceLists[at], anchorsOf(layout, shapes)) << label;
}

// Applies @p op to the whole level as one tile, outside a run, so that what it
// throws arrives as it is. What it emits goes nowhere.
void applyToLevel(Operation& op, const Layout& layout, const Rasters& rasters) {
    const Rect64 tile{0, 0, layout.width(), layout.height()};
    const int64_t h = op.halo().left;
    const Rect64 halo{-h, -h, tile.width + 2 * h, tile.height + 2 * h};
    std::vector<float> samples;
    for (int64_t y = halo.y; y < halo.bottom(); ++y) {
        for (int64_t x = halo.x; x < halo.right(); ++x) {
            samples.push_back(static_cast<float>(layout.pixel(x, y)));
        }
    }
    const BlockPlane inPlane{samples.data(), DataType::Float32, halo.width * 4, 0};
    const BlockView input(halo.width, halo.height, halo, 0, &inPlane, 1);
    std::vector<int32_t> labels(static_cast<size_t>(tile.area()), 0);
    const BlockPlane outPlane{labels.data(), DataType::Int32, tile.width * 4, 0};
    BlockView output(tile.width, tile.height, tile, 0, &outPlane, 1);
    std::vector<std::vector<int64_t>> anchors(rasters.size());
    std::vector<BlockView> views;
    views.reserve(rasters.size());
    detail::OperationContextState state;
    for (size_t r = 0; r < rasters.size(); ++r) {
        anchors[r].resize(static_cast<size_t>(halo.area()));
        const BlockPlane plane{anchors[r].data(), DataType::Int64, halo.width * 8, 0};
        views.emplace_back(halo.width, halo.height, halo, 0, &plane, 1);
        rasters[r].second->fillTile(views.back());
        state.auxiliaries.emplace_back(rasters[r].first, &views.back());
    }
    state.input = &input;
    state.output = &output;
    state.tileRectAtLevel = state.tileRect = state.levelRectAtLevel = tile;
    state.haloRectAtLevel = state.haloRect = halo;
    state.targetLayer = ts::objectsLayer();
    state.seamFragment = [](const Polygon&, LayerId, const IntensityPartial*, int32_t, int64_t, int64_t,
                            const detail::ProvenanceTags&, bool) {};
    op.apply(*detail::makeOperationContext(std::move(state)));
}

RefineAction mergeAction(const char* binding, int32_t distancePx) {
    return RefineAction().select(binding).mergeDistancePx(distancePx);
}

} // namespace

TEST(RefineObjects, MergeTouchingEmitsOneObjectWithEveryEdge) {
    const Layout layout = clumpLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource both = layout.selection({0, 1});
    const Tagged merged = run(layout, defaults().addAction(mergeAction("both", 0)), {{"raw", &raw}, {"both", &both}});
    ASSERT_EQ(merged.objects.size(), 1u);
    expectObjectAt(merged, layout, 80, 40, areaOf(layout, 0) + areaOf(layout, 1), {0, 1});
    expectCounts(merged, 0, 0, 0);
    expectMerged(merged, 1);
}

TEST(RefineObjects, UnifyWithinDistanceBridgesTheGap) {
    const Layout layout = pairLayout(3);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource all = layout.selection({0, 1, 2});
    const Rasters rasters{{"raw", &raw}, {"all", &all}};
    const int64_t disc = areaOf(layout, 0);

    const Tagged within = run(layout, defaults().addAction(mergeAction("all", 3)), rasters);
    ASSERT_EQ(within.objects.size(), 2u);
    const int64_t bridge = bridgeArea(layout, 0, 1, 3);
    EXPECT_GT(bridge, 3);
    expectObjectAt(within, layout, 40, 40, disc + areaOf(layout, 1) + bridge, {0, 1}, "distance 3");
    EXPECT_EQ(objectHolding(within, 40, 40), objectHolding(within, 60, 40));
    EXPECT_EQ(objectHolding(within, 40, 40), objectHolding(within, 50, 40)) << "the gap is filled";
    expectObjectAt(within, layout, 120, 40, disc, {2}, "distance 3, the far disc");
    expectCounts(within, 0, 0, 0, "distance 3");
    expectMerged(within, 1, "distance 3");

    const Tagged below = run(layout, defaults().addAction(mergeAction("all", 2)), rasters);
    ASSERT_EQ(below.objects.size(), 3u);
    expectObjectAt(below, layout, 40, 40, disc, {0}, "distance 2");
    expectObjectAt(below, layout, 60, 40, disc, {1}, "distance 2");
    expectObjectAt(below, layout, 120, 40, disc, {2}, "distance 2, the far disc");
    expectCounts(below, 0, 0, 0, "distance 2");
    expectMerged(below, 0, "distance 2");
}

TEST(RefineObjects, CornerContactIsGapOne) {
    const Layout layout = cornerLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource both = layout.selection({0, 1});
    const Rasters rasters{{"raw", &raw}, {"both", &both}};

    const Tagged touching = run(layout, defaults().addAction(mergeAction("both", 0)), rasters);
    ASSERT_EQ(touching.objects.size(), 2u);
    expectObjectAt(touching, layout, 20, 20, 36, {0}, "distance 0");
    expectObjectAt(touching, layout, 31, 31, 36, {1}, "distance 0");
    expectMerged(touching, 0, "distance 0");

    // Both pixels beside the corner are filled, the path's and its mirror: each
    // is at distance 1 from either square, and 1 + 1 <= sqrt(2) + 1 (the lens).
    const Tagged filled = run(layout, defaults().addAction(mergeAction("both", 1)), rasters);
    ASSERT_EQ(filled.objects.size(), 1u);
    expectObjectAt(filled, layout, 20, 20, 72 + 2, {0, 1}, "distance 1");
    expectMerged(filled, 1, "distance 1");
}

TEST(RefineObjects, GroupOfOneInAMergingActionPassesThrough) {
    const Layout layout = pairLayout(10);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource all = layout.selection({0, 1, 2});
    const Rasters rasters{{"raw", &raw}, {"all", &all}};
    const Tagged passed = run(layout, defaults().addAction(mergeAction("all", 3)), rasters);
    ASSERT_EQ(passed.objects.size(), 3u);
    ts::expectSameObjects(run(layout, defaults(), rasters).objects, passed.objects, "unchanged");
    expectCounts(passed, 0, 0, 0, "merging");
    expectMerged(passed, 0, "merging");
    // The same empty chain in an action that merges nothing removes.
    const Tagged removed = run(layout, defaults().addAction(RefineAction().select("all")), rasters);
    EXPECT_TRUE(removed.objects.empty());
    expectCounts(removed, 3, 0, 0, "not merging");
    expectMerged(removed, 0, "not merging");
}

TEST(RefineObjects, MergeThenSplitRedrawsTheClump) {
    const Layout layout = clumpLayout();
    // The raw cut is off-centre.
    ASSERT_GT(static_cast<double>(areaOf(layout, 0)), 1.1 * static_cast<double>(areaOf(layout, 1)));
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource both = layout.selection({0, 1});
    const Tagged redrawn =
        run(layout, defaults().addAction(splitAction("both").mergeDistancePx(0).maximumNeckRatio(0.85)),
            {{"raw", &raw}, {"both", &both}});
    ASSERT_EQ(redrawn.objects.size(), 2u);
    const double a = measurement(redrawn.objects[0], "area");
    const double b = measurement(redrawn.objects[1], "area");
    EXPECT_LT(std::abs(a - b), 0.1 * std::min(a, b)) << a << " and " << b;
    EXPECT_EQ(a + b, static_cast<double>(areaOf(layout, 0) + areaOf(layout, 1)));
    std::set<int64_t> covered;
    for (size_t i = 0; i < redrawn.objects.size(); ++i) {
        std::set<int64_t> shared;
        for (int64_t y = 0; y < layout.height(); ++y) {
            for (int64_t x = 0; x < layout.width(); ++x) {
                if (layout.shapeAt(x, y) >= 0 && redrawn.objects[i].geometry().contains(Point64{x, y})) {
                    shared.insert(layout.anchorAt(x, y));
                }
            }
        }
        EXPECT_EQ(redrawn.provenanceLists[i], std::vector<int64_t>(shared.begin(), shared.end())) << i;
        covered.insert(shared.begin(), shared.end());
    }
    EXPECT_EQ(covered, (std::set<int64_t>{layout.anchor(0), layout.anchor(1)}));
    expectCounts(redrawn, 0, 0, 0);
    expectMerged(redrawn, 1);
}

// A piece with no member's pixel, lying in a bridge, derives from the whole group.
TEST(RefineObjects, PieceInABridgeTakesTheWholeGroup) {
    const Layout layout = pairLayout(3);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource pair = layout.selection({0, 1});
    // The background is brighter than every disc, so the threshold keeps the bridge alone.
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene({{layout.width(), layout.height(), 0, 0}},
                                              {slideio::DataType::DT_Float32}, [copy](int, int64_t x, int64_t y) {
                                                  return copy.shapeAt(x, y) >= 0 ? copy.pixel(x, y) : 300.0;
                                              });
    Tagged bridge;
    bridge.objects = ts::runWithRasters(
        scene, specOf(defaults().addAction(thresholdAction("pair", 250.0).mergeDistancePx(3))), 256,
        {{"raw", &raw}, {"pair", &pair}}, 4, &bridge.provenance, &bridge.joinKeys, &bridge.counts, nullptr,
        &bridge.provenanceLists);
    ASSERT_EQ(bridge.objects.size(), 2u);
    expectObjectAt(bridge, layout, 50, 40, bridgeArea(layout, 0, 1, 3), {0, 1});
    EXPECT_EQ(objectHolding(bridge, 40, 40), -1);
    expectObjectAt(bridge, layout, 120, 40, areaOf(layout, 2), {2}, "in no selection");
    expectCounts(bridge, 0, 0, 0);
    expectMerged(bridge, 1);
}

TEST(RefineObjects, FirstOwningActionWins) {
    const Layout layout = pairLayout(1);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource first = layout.selection({0});
    ts::AnchorSource both = layout.selection({0, 1});
    const Tagged owned =
        run(layout, defaults().addAction(RefineAction().select("first")).addAction(mergeAction("both", 2)),
            {{"raw", &raw}, {"first", &first}, {"both", &both}});
    ASSERT_EQ(owned.objects.size(), 2u);
    EXPECT_EQ(objectHolding(owned, 40, 40), -1) << "removed by the first action";
    expectObjectAt(owned, layout, 58, 40, areaOf(layout, 1), {1}, "a group of one");
    expectObjectAt(owned, layout, 120, 40, areaOf(layout, 2), {2}, "in no selection");
    expectCounts(owned, 1, 0, 0);
    expectMerged(owned, 0);
}

TEST(RefineObjects, UnselectedNeighbourNeverJoins) {
    const Layout layout = pairLayout(1);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource ends = layout.selection({0, 2});
    const Rasters rasters{{"raw", &raw}, {"ends", &ends}};
    const Tagged untouched = run(layout, defaults(), rasters);
    const Tagged near = run(layout, defaults().addAction(mergeAction("ends", 5)), rasters);
    ASSERT_EQ(near.objects.size(), 3u);
    ts::expectSameObjects(untouched.objects, near.objects, "distance 5");
    expectObjectAt(near, layout, 58, 40, areaOf(layout, 1), {1}, "the unselected disc");
    expectMerged(near, 0, "distance 5");
    // Within the distance of each other (63 pixels), but the unselected disc
    // lies on the way: still apart, and no bridge covers it.
    const Tagged obstructed =
        run(layout, defaults().maximumObjectSizePx(128).addAction(mergeAction("ends", 64)), rasters);
    ts::expectSameObjects(untouched.objects, obstructed.objects, "distance 64");
    expectMerged(obstructed, 0, "distance 64");
}

TEST(RefineObjects, ContinuityKeepsADarkGapApart) {
    const Layout layout = pairLayout(2);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource pair = layout.selection({0, 1});
    // Plane 0 is 1 in the discs and @p background outside them.
    const auto merged = [&](double background, double fraction) {
        const Layout copy = layout;
        const auto scene = ts::makeSyntheticScene({{layout.width(), layout.height(), 0, 0}},
                                                  {slideio::DataType::DT_Float32},
                                                  [copy, background](int, int64_t x, int64_t y) {
                                                      return copy.shapeAt(x, y) >= 0 ? 1.0 : background;
                                                  });
        Tagged result;
        result.objects = ts::runWithRasters(
            scene, specOf(defaults().addAction(mergeAction("pair", 2).minimumBridgeIntensityFraction(fraction))), 256,
            {{"raw", &raw}, {"pair", &pair}}, 4, &result.provenance, &result.joinKeys, &result.counts);
        EXPECT_EQ(result.objects.size(), 3u - static_cast<size_t>(result.counts.merged));
        return result.counts.merged;
    };
    EXPECT_EQ(merged(0.1, 0.5), 0) << "a dark gap";
    EXPECT_EQ(merged(0.1, 0.0), 1) << "the criterion off";
    EXPECT_EQ(merged(0.8, 0.5), 1) << "a bright gap";
}

TEST(RefineObjects, GroupOversizePolicies) {
    const Layout layout = pairLayout(3);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource pair = layout.selection({0, 1});
    const Rasters rasters{{"raw", &raw}, {"pair", &pair}};
    // Each disc is 17 wide and fits 20; their group is 37 wide.
    const RefineObjectsParameters parameters = defaults().maximumObjectSizePx(20).addAction(mergeAction("pair", 3));
    const auto with = [&](OversizeObjects policy) {
        return RefineObjectsParameters(parameters).oversizeObjects(policy);
    };

    const std::vector<ObjectRecord> untouched = run(layout, defaults(), rasters).objects;
    for (const int32_t tile : {32, 256}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Tagged kept = run(layout, with(OversizeObjects::Keep), rasters, tile);
        ts::expectSameObjects(untouched, kept.objects, "Keep, " + label);
        expectObjectAt(kept, layout, 40, 40, areaOf(layout, 0), {0}, "Keep, " + label);
        expectObjectAt(kept, layout, 60, 40, areaOf(layout, 1), {1}, "Keep, " + label);
        expectCounts(kept, 0, 0, 2, "Keep, " + label);
        expectMerged(kept, 0, "Keep, " + label);
        if (tile == 32) {
            // Both discs cross the seam at 64 or 32: merged under the raw
            // anchor's key with bit 62 set.
            for (const int32_t shape : {0, 1}) {
                const int32_t i = objectAnchoredAt(kept.objects, layout.anchor(shape));
                ASSERT_GE(i, 0) << shape;
                EXPECT_EQ(kept.joinKeys[static_cast<size_t>(i)], layout.anchor(shape) | (int64_t(1) << 62)) << shape;
            }
        }

        const Tagged dropped = run(layout, with(OversizeObjects::Drop), rasters, tile);
        ASSERT_EQ(dropped.objects.size(), 1u) << label;
        EXPECT_EQ(objectAnchoredAt(dropped.objects, layout.anchor(2)), 0) << label;
        expectCounts(dropped, 0, 0, 2, "Drop, " + label);
        expectMerged(dropped, 0, "Drop, " + label);
    }

    // A run reports any failing tile as a TileError: the operation's own type
    // shows on its apply().
    EXPECT_THROW(applyToLevel(*makeRefineObjects(with(OversizeObjects::Fail)), layout, rasters), InvalidArgumentError);
    EXPECT_NO_THROW(applyToLevel(*makeRefineObjects(with(OversizeObjects::Drop)), layout, rasters));
    const std::string message = failureOf([&] { run(layout, with(OversizeObjects::Fail), rasters); });
    EXPECT_TRUE(contains(message, kName)) << message;
    EXPECT_TRUE(contains(message, "the group of 2 objects whose first is anchored at level-0 pixel (40, 32)")) << message;
    EXPECT_TRUE(contains(message, "37 x 17")) << message;
    EXPECT_TRUE(contains(message, "maximumObjectSizePx (20)")) << message;
}

TEST(RefineObjects, MergedCountIsMembersMinusGroups) {
    // A chain of four touching squares over the 64-pixel seam, and a pair.
    std::vector<Shape> shapes(6);
    for (int64_t k = 0; k < 4; ++k) {
        shapes[static_cast<size_t>(k)].rects = {{50 + 8 * k, 60, 8, 8}};
    }
    shapes[4].rects = {{120, 20, 8, 8}};
    shapes[5].rects = {{120, 28, 8, 8}};
    const Layout layout(300, 140, std::move(shapes));
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource all = layout.selection({0, 1, 2, 3, 4, 5});
    Tagged reference;
    for (const int32_t tile : {257, 64}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Tagged merged =
            run(layout, defaults().addAction(mergeAction("all", 0)), {{"raw", &raw}, {"all", &all}}, tile);
        ASSERT_EQ(merged.objects.size(), 2u) << label;
        expectObjectAt(merged, layout, 50, 60, 4 * 64, {0, 1, 2, 3}, label);
        expectObjectAt(merged, layout, 120, 20, 2 * 64, {4, 5}, label);
        expectCounts(merged, 0, 0, 0, label);
        expectMerged(merged, (4 - 1) + (2 - 1), label);
        if (tile == 257) {
            reference = merged;
        } else {
            ts::expectSameObjects(reference.objects, merged.objects, label);
        }
    }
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
    expectCounts(split, 0, 0, 0, "split");
    expectMerged(split, 0);

    // The cut is as long as the halves are wide: the disc is kept whole, as
    // unrefined.
    const Tagged kept = run(layout, defaults().addAction(basins(0.85)), rasters);
    ASSERT_EQ(kept.objects.size(), 1u);
    EXPECT_EQ(objectAnchoredAt(kept.objects, layout.anchor(0)), 0);
    EXPECT_EQ(kept.provenance[0], layout.anchor(0));
    EXPECT_EQ(measurement(kept.objects[0], "area"), static_cast<double>(area));
    expectCounts(kept, 0, 1, 0, "kept whole");
    expectMerged(kept, 0);
    ts::expectSameObjects(run(layout, defaults(), rasters).objects, kept.objects, "kept whole");
    const Tagged kept32 = run(layout, defaults().addAction(basins(0.85)), rasters, 32);
    ts::expectSameObjects(kept.objects, kept32.objects, "32-pixel tiles");
    expectCounts(kept32, 0, 1, 0, "32-pixel tiles");
    expectMerged(kept32, 0);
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

namespace {

// The tile sizes the invariance tests run at, and the reference's, which holds
// the whole 700-pixel level in one tile.
constexpr int32_t kTileSizes[] = {64, 100, 257};
constexpr int32_t kWholeLevel = 1024;
constexpr int64_t kSeamSide = 700;

// A 700 x 700 level whose selected objects cross every seam of 64-, 100- and
// 257-pixel tiles: twelve two-disc clumps (one with a knob the absorption
// takes), a two-disc object whose split the neck test refuses, four pale
// blobs, one object in both selections and a bar wider than
// maximumObjectSizePx, among twenty singles in no selection.
struct SeamScene {
    std::vector<int32_t> clumps;
    std::vector<int32_t> blobs;
    std::vector<int32_t> singles;
    int32_t neck = -1;
    int32_t shared = -1;
    int32_t bar = -1;
    Layout layout{1, 1, {}};
};

// A clump of two discs of radius 12, centres 18 apart, across or down.
Shape across(int64_t cx, int64_t cy) {
    Shape shape;
    shape.discs = {{cx, cy, 12}, {cx + 18, cy, 12}};
    return shape;
}

Shape down(int64_t cx, int64_t cy) {
    Shape shape;
    shape.discs = {{cx, cy, 12}, {cx, cy + 18, 12}};
    return shape;
}

Shape disc(int64_t cx, int64_t cy, int64_t r) {
    Shape shape;
    shape.discs = {{cx, cy, r}};
    return shape;
}

SeamScene seamScene() {
    SeamScene scene;
    std::vector<Shape> shapes;
    const auto add = [&shapes](Shape shape) {
        shapes.push_back(std::move(shape));
        return static_cast<int32_t>(shapes.size()) - 1;
    };
    // Each clump's box crosses the seams named beside it (columns | rows).
    scene.clumps = {
        add(across(56, 60)),   // 64 | 64
        add(across(98, 126)),  // 100, 128 | 128
        add(across(180, 194)), // 192, 200 | 192, 200
        add(across(240, 256)), // 256, 257 | 256, 257
        add(across(295, 310)), // 300, 320 | 300, 320
        add(across(375, 390)), // 384, 400 | 384, 400
        add(across(440, 448)), // 448 | 448
        add(across(495, 507)), // 500, 512, 514 | 500, 512, 514
        add(across(570, 640)), // 576, 600 | 640
        add(down(640, 580)),   // 640 | 576, 600
        add(across(150, 95)),  // - | 100
    };
    // The knob makes a third basin, under minimumPieceAreaPx (30).
    Shape knobbed = across(330, 160);
    knobbed.rects = {{361, 159, 3, 3}};
    scene.clumps.push_back(add(knobbed)); // 320 | -
    // Centres 10 apart: the cut is nearly as long as the halves are wide.
    Shape neck;
    neck.discs = {{120, 250, 12}, {130, 250, 12}};
    scene.neck = add(neck); // 128 | 256, 257
    scene.blobs = {add(disc(200, 64, 9)), add(disc(400, 128, 9)), add(disc(514, 300, 9)), add(disc(257, 448, 9))};
    scene.shared = add(disc(600, 400, 10)); // 600 | 400
    Shape bar;
    bar.rects = {{20, 20, 90, 6}}; // 64, 100 | -
    scene.bar = add(bar);
    const std::pair<int64_t, int64_t> singles[] = {
        {30, 150},  {30, 300},  {30, 450},  {30, 600},  {30, 680},  {170, 350}, {170, 500},
        {170, 650}, {330, 40},  {330, 500}, {330, 640}, {460, 40},  {460, 250}, {460, 560},
        {600, 40},  {600, 200}, {680, 120}, {680, 300}, {680, 470}, {250, 560}};
    for (const auto& centre : singles) {
        scene.singles.push_back(add(disc(centre.first, centre.second, 10)));
    }
    scene.layout = Layout(kSeamSide, kSeamSide, std::move(shapes));
    return scene;
}

// Junk removed first; then clumps split, slivers absorbed and wide cuts refused.
RefineObjectsParameters seamParameters(OversizeObjects oversize, double neckRatio = 0.85) {
    return defaults()
        .oversizeObjects(oversize)
        .addAction(RefineAction().select("junk"))
        .addAction(splitAction("clumps").maximumNeckRatio(neckRatio).minimumPieceAreaPx(30));
}

// The rasters of the seam scene: junk holds the blobs and the shared object,
// clumps the clumps, the neck object, the shared object and the bar.
struct SeamRasters {
    explicit SeamRasters(const SeamScene& scene)
        : raw(scene.layout.raw()),
          junk(scene.layout.selection(junkOf(scene))),
          clumps(scene.layout.selection(clumpsOf(scene))) {}

    static std::set<int32_t> junkOf(const SeamScene& scene) {
        std::set<int32_t> selected(scene.blobs.begin(), scene.blobs.end());
        selected.insert(scene.shared);
        return selected;
    }
    static std::set<int32_t> clumpsOf(const SeamScene& scene) {
        std::set<int32_t> selected(scene.clumps.begin(), scene.clumps.end());
        selected.insert({scene.neck, scene.shared, scene.bar});
        return selected;
    }
    Rasters all() { return {{"raw", &raw}, {"junk", &junk}, {"clumps", &clumps}}; }

    ts::AnchorSource raw;
    ts::AnchorSource junk;
    ts::AnchorSource clumps;
};

// Whether a box from @p from, @p extent long, has pixels on both sides of the
// seam before column or row @p seam.
bool crosses(int64_t from, int64_t extent, int64_t seam) { return from < seam && from + extent > seam; }

// The size and merge distance the merge tiling tests run with.
constexpr int32_t kSeamSize = 48;
constexpr int32_t kSeamDistance = 4;

// A 700 x 700 level of objects to merge within kSeamDistance, over the seams
// of 64-, 100- and 257-pixel tiles.
struct MergeScene {
    std::vector<std::vector<int32_t>> groups;   // selected, each merging into one object within kSeamSize
    std::vector<std::vector<int32_t>> bridged;  // those of the groups with a gap between their members
    std::vector<std::vector<int32_t>> oversize; // selected, each merging into one wider than kSeamSize
    std::vector<int32_t> alone;                 // selected, a group of one
    std::vector<int32_t> unselected;
    std::vector<int32_t> bright; // the one of the groups that the continuity test checks merges
    std::vector<int32_t> dark;   // the one of the groups whose gap continuityPixel() darkens
    Layout layout{1, 1, {}};

    std::set<int32_t> selected() const {
        std::set<int32_t> shapes(alone.begin(), alone.end());
        for (const auto* list : {&groups, &oversize}) {
            for (const std::vector<int32_t>& group : *list) {
                shapes.insert(group.begin(), group.end());
            }
        }
        return shapes;
    }
    // What merging the groups counts: the members less the groups.
    int64_t mergedCount() const {
        int64_t merged = 0;
        for (const std::vector<int32_t>& group : groups) {
            merged += static_cast<int64_t>(group.size()) - 1;
        }
        return merged;
    }
};

MergeScene mergeSeamScene() {
    MergeScene scene;
    std::vector<Shape> shapes;
    const auto add = [&shapes](Shape shape) {
        shapes.push_back(std::move(shape));
        return static_cast<int32_t>(shapes.size()) - 1;
    };
    const auto rect = [&add](int64_t x, int64_t y, int64_t width, int64_t height) {
        Shape shape;
        shape.rects = {{x, y, width, height}};
        return add(shape);
    };
    // Two discs of radius 10, the second (dx, dy) from the first: in a row or a
    // column 21 + gap apart, touching at a corner (gap 1) 15 down and aside.
    const auto pair = [&](int64_t cx, int64_t cy, int64_t dx, int64_t dy) {
        const int32_t first = add(disc(cx, cy, 10));
        scene.groups.push_back({first, add(disc(cx + dx, cy + dy, 10))});
        if (std::abs(dx) + std::abs(dy) > 21) {
            scene.bridged.push_back(scene.groups.back());
        }
    };
    // The seams each bridge or contact lies over (columns | rows).
    pair(51, 64, 25, 0);     // gap 4: 64 | 64
    pair(200, 87, 0, 25);    // gap 4: 200 | 100
    pair(244, 257, 25, 0);   // gap 4: 256, 257 | 257
    pair(320, 115, 0, 25);   // gap 4: 320 | 128
    pair(388, 400, 23, 0);   // gap 2: 400 | 400
    pair(514, 502, 0, 23);   // gap 2: 514 | 514
    pair(180, 192, 23, 0);   // gap 2: 192 | 192
    pair(292, 292, 15, 15);  // gap 1: 300 | 300
    pair(440, 440, 15, 15);  // gap 1: 448 | 448
    pair(506, 249, 15, 15);  // gap 1: 514 | 257
    pair(607, 120, -15, 15); // gap 1: 600 | 128
    pair(53, 300, 21, 0);    // touching: 64 | -
    pair(100, 189, 0, 21);   // touching: - | 200
    pair(246, 514, 21, 0);   // touching: 257 | -
    pair(400, 245, 0, 23);   // gap 2, bright in continuityPixel(): 400 | 256, 257
    scene.bright = scene.groups.back();
    pair(245, 400, 23, 0);   // gap 2, dark in continuityPixel(): 256, 257 | 400
    scene.dark = scene.groups.back();
    // Three touching squares in a row, then in a column.
    scene.groups.push_back({rect(488, 94, 12, 12), rect(500, 94, 12, 12), rect(512, 94, 12, 12)});    // 500, 512 | 100
    scene.groups.push_back({rect(634, 628, 12, 12), rect(634, 640, 12, 12), rect(634, 652, 12, 12)}); // 640 | 640
    // Discs 25 wide at gap 3, 53 together; and bars as wide as the size at gap 4,
    // whose lens reaches past their ends: oversize through the bridge alone.
    const int32_t left = add(disc(186, 257, 12));
    scene.oversize.push_back({left, add(disc(214, 257, 12))});                // 200 | 257
    scene.oversize.push_back({rect(490, 392, 48, 6), rect(490, 402, 48, 6)}); // 500, 512, 514 | 400
    for (const auto& centre : {std::make_pair(30, 450), std::make_pair(600, 300), std::make_pair(350, 560),
                               std::make_pair(450, 620), std::make_pair(170, 640)}) {
        scene.alone.push_back(add(disc(centre.first, centre.second, 10)));
    }
    // An unselected disc 2 from a selected one, and an unselected wall between
    // two selected discs at gap 4.
    scene.alone.push_back(add(disc(588, 500, 10)));
    scene.unselected.push_back(add(disc(611, 500, 10))); // 600 | 500
    scene.alone.push_back(add(disc(563, 576, 10)));
    scene.alone.push_back(add(disc(588, 576, 10)));
    scene.unselected.push_back(rect(575, 566, 2, 21)); // 576 | 576
    scene.layout = Layout(kSeamSide, kSeamSide, std::move(shapes));
    return scene;
}

// The fraction the continuity tiling test runs with.
constexpr double kSeamFraction = 0.5;
// The one column of the dark pair's two-pixel gap that continuityPixel() darkens:
// the first column after the seam at 257, the second after the one at 256.
constexpr int64_t kDarkColumn = 257;

// Plane 0 for the continuity criterion: the scene's samples on the objects (at
// least 56, on the rim of the radius-12 discs), 90 between them, which every gap
// passes at kSeamFraction, and 10 in the dark pair's gap at kDarkColumn.
// @p dark is the box of the dark pair's first disc, whose rows the gap has.
double continuityPixel(const Layout& layout, const Rect64& dark, int64_t x, int64_t y) {
    if (layout.shapeAt(x, y) >= 0) {
        return layout.pixel(x, y);
    }
    return x == kDarkColumn && y >= dark.y && y < dark.y + dark.height ? 10.0 : 90.0;
}

// The bounding box of the bridge between two shapes that do not touch.
Rect64 bridgeBox(const Layout& layout, int32_t x, int32_t y, int64_t d) {
    const std::vector<int32_t> bridge = bridgeOf(layout, x, y, d);
    int64_t minX = layout.width(), minY = layout.height(), maxX = -1, maxY = -1;
    for (int64_t i = 0; i < static_cast<int64_t>(bridge.size()); ++i) {
        if (bridge[static_cast<size_t>(i)] != 0) {
            minX = std::min(minX, i % layout.width());
            maxX = std::max(maxX, i % layout.width());
            minY = std::min(minY, i / layout.width());
            maxY = std::max(maxY, i / layout.width());
        }
    }
    return Rect64{minX, minY, maxX - minX + 1, maxY - minY + 1};
}

// How many objects of @p run carry exactly the tags @p anchors.
int32_t countListed(const Tagged& run, const std::vector<int64_t>& anchors) {
    return static_cast<int32_t>(std::count(run.provenanceLists.begin(), run.provenanceLists.end(), anchors));
}

// How many objects of @p run derive from a shape of @p shapes.
int32_t countDerived(const Tagged& run, const Layout& layout, const std::vector<int32_t>& shapes) {
    const std::vector<int64_t> anchors = anchorsOf(layout, shapes);
    return static_cast<int32_t>(
        std::count_if(run.provenanceLists.begin(), run.provenanceLists.end(), [&](const std::vector<int64_t>& list) {
            return std::any_of(anchors.begin(), anchors.end(), [&list](int64_t anchor) {
                return std::find(list.begin(), list.end(), anchor) != list.end();
            });
        }));
}

// Expects what merging the scene gives: each group but @p apart as one object
// with its members' anchors, and every other object, those of @p apart and an
// oversize group's members included, as it is.
void expectMergedScene(const Tagged& run, const MergeScene& scene, const std::vector<int32_t>& apart) {
    std::vector<std::vector<int32_t>> expected;
    int64_t merged = scene.mergedCount();
    for (const std::vector<int32_t>& group : scene.groups) {
        if (group != apart) {
            expected.push_back(group);
        }
    }
    if (!apart.empty()) {
        merged -= static_cast<int64_t>(apart.size()) - 1;
    }
    std::vector<int32_t> single = apart;
    for (const std::vector<int32_t>& group : scene.oversize) {
        single.insert(single.end(), group.begin(), group.end());
    }
    single.insert(single.end(), scene.alone.begin(), scene.alone.end());
    single.insert(single.end(), scene.unselected.begin(), scene.unselected.end());
    for (const int32_t s : single) {
        expected.push_back({s});
    }
    ASSERT_EQ(run.objects.size(), expected.size());
    for (const std::vector<int32_t>& shapes : expected) {
        EXPECT_EQ(countListed(run, anchorsOf(scene.layout, shapes)), 1) << "shape " << shapes[0];
    }
    expectCounts(run, 0, 0, 4, "reference");
    expectMerged(run, merged, "reference");
}

// Expects the run at some tile size to be the reference's: the same objects
// (ids, geometries, areas and the rest), tag lists and counts, each object
// joined across seams under the key its own first pixel gives, or an oversize
// group's member under its raw anchor with bit 62 set.
void expectSameRun(const Tagged& reference, const Tagged& tiled, const MergeScene& scene, const std::string& label) {
    ts::expectSameObjects(reference.objects, tiled.objects, label);
    EXPECT_EQ(tiled.provenanceLists, reference.provenanceLists) << label;
    expectCounts(tiled, reference.counts.removed, reference.counts.keptWhole, reference.counts.oversize, label);
    expectMerged(tiled, reference.counts.merged, label);
    std::set<int64_t> oversize;
    for (const std::vector<int32_t>& group : scene.oversize) {
        for (const int32_t s : group) {
            oversize.insert(scene.layout.anchor(s));
        }
    }
    int32_t joined = 0;
    for (size_t i = 0; i < tiled.objects.size(); ++i) {
        const Point64 first = tiled.objects[i].geometry().anchor();
        const int64_t anchor = packed(first.x, first.y);
        const int64_t key = oversize.count(anchor) != 0 ? anchor | (int64_t(1) << 62) : anchor;
        if (tiled.joinKeys[i] != 0) {
            ++joined;
            EXPECT_EQ(tiled.joinKeys[i], key) << label << ": the object at (" << first.x << ", " << first.y << ")";
        }
    }
    EXPECT_GT(joined, 0) << label;
}

// How many objects carry provenance @p anchor.
int32_t countTagged(const Tagged& refined, int64_t anchor) {
    return static_cast<int32_t>(std::count(refined.provenance.begin(), refined.provenance.end(), anchor));
}

} // namespace

TEST(RefineObjects, TilingInvariantAtThreeSizes) {
    const SeamScene scene = seamScene();
    const Layout& layout = scene.layout;
    ASSERT_FALSE(layout.shapesTouch());
    std::set<int32_t> selected = SeamRasters::junkOf(scene);
    const std::set<int32_t> clumps = SeamRasters::clumpsOf(scene);
    selected.insert(clumps.begin(), clumps.end());
    std::vector<Rect64> boxes;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        boxes.push_back(layout.box(s));
    }
    // Every seam of every tile size, column and row, is crossed by a selected object.
    for (const int32_t tile : kTileSizes) {
        for (int64_t seam = tile; seam < kSeamSide; seam += tile) {
            bool column = false;
            bool row = false;
            for (const int32_t s : selected) {
                const Rect64& box = boxes[static_cast<size_t>(s)];
                column = column || crosses(box.x, box.width, seam);
                row = row || crosses(box.y, box.height, seam);
            }
            EXPECT_TRUE(column) << "no selected object crosses column seam " << seam << " of " << tile;
            EXPECT_TRUE(row) << "no selected object crosses row seam " << seam << " of " << tile;
        }
    }
    // At least six clumps are cut by a seam of 64-pixel tiles.
    int32_t cut = 0;
    for (const int32_t s : scene.clumps) {
        const Rect64& box = boxes[static_cast<size_t>(s)];
        cut += box.x / 64 != (box.x + box.width - 1) / 64 || box.y / 64 != (box.y + box.height - 1) / 64 ? 1 : 0;
    }
    EXPECT_GE(cut, 6);
    // The neck object and the bar cross seams too; the bar is oversize.
    const Rect64& neckBox = boxes[static_cast<size_t>(scene.neck)];
    const Rect64& barBox = boxes[static_cast<size_t>(scene.bar)];
    EXPECT_TRUE(crosses(neckBox.x, neckBox.width, 128));
    EXPECT_TRUE(crosses(barBox.x, barBox.width, 64));
    EXPECT_GT(barBox.width, 64);

    SeamRasters rasters(scene);
    for (const OversizeObjects oversize : {OversizeObjects::Keep, OversizeObjects::Drop}) {
        const bool keep = oversize == OversizeObjects::Keep;
        const std::string policy = keep ? "Keep" : "Drop";
        const RefineObjectsParameters parameters = seamParameters(oversize);
        const Tagged reference = run(layout, parameters, rasters.all(), kWholeLevel);
        // The reference does what the scene is built for: each clump in two,
        // the junk and the shared object removed, the neck object whole, the
        // bar as the policy says, the singles unchanged.
        for (const int32_t s : scene.clumps) {
            EXPECT_EQ(countTagged(reference, layout.anchor(s)), 2) << policy << ": clump " << s;
        }
        for (const int32_t s : SeamRasters::junkOf(scene)) {
            EXPECT_EQ(countTagged(reference, layout.anchor(s)), 0) << policy << ": junk " << s;
        }
        EXPECT_EQ(countTagged(reference, layout.anchor(scene.neck)), 1) << policy;
        EXPECT_GE(objectAnchoredAt(reference.objects, layout.anchor(scene.neck)), 0) << policy;
        EXPECT_EQ(countTagged(reference, layout.anchor(scene.bar)), keep ? 1 : 0) << policy;
        for (const int32_t s : scene.singles) {
            EXPECT_GE(objectAnchoredAt(reference.objects, layout.anchor(s)), 0) << policy << ": single " << s;
        }
        EXPECT_EQ(reference.objects.size(), 2 * scene.clumps.size() + 1 + scene.singles.size() + (keep ? 1 : 0))
            << policy;
        // The counts: the junk and the shared object removed, the neck object
        // kept whole, the bar oversize under either policy; the same at every
        // tile size.
        expectCounts(reference, static_cast<int64_t>(SeamRasters::junkOf(scene).size()), 1, 1, policy);
        expectMerged(reference, 0);
        for (const int32_t tile : kTileSizes) {
            const std::string label = policy + ", " + std::to_string(tile) + "-pixel tiles";
            const Tagged tiled = run(layout, parameters, rasters.all(), tile);
            ts::expectSameObjects(reference.objects, tiled.objects, label);
            EXPECT_EQ(tiled.provenance, reference.provenance) << label;
            expectCounts(tiled, reference.counts.removed, reference.counts.keptWhole, reference.counts.oversize,
                         label);
            expectMerged(tiled, 0);
        }
    }
    // The neck test is what keeps the neck object whole: every split accepted, it is in two.
    const Tagged accepting = run(layout, seamParameters(OversizeObjects::Keep, 1.0), rasters.all(), kWholeLevel);
    EXPECT_EQ(countTagged(accepting, layout.anchor(scene.neck)), 2);
}

TEST(RefineObjects, MergeTilingInvariantAtThreeSizes) {
    const MergeScene scene = mergeSeamScene();
    const Layout& layout = scene.layout;
    // At every tile size a bridge crosses a column seam and a bridge a row seam.
    for (const int32_t tile : kTileSizes) {
        bool column = false;
        bool row = false;
        for (const std::vector<int32_t>& group : scene.bridged) {
            const Rect64 box = bridgeBox(layout, group[0], group[1], kSeamDistance);
            for (int64_t seam = tile; seam < kSeamSide; seam += tile) {
                column = column || crosses(box.x, box.width, seam);
                row = row || crosses(box.y, box.height, seam);
            }
        }
        EXPECT_TRUE(column) << "no bridge crosses a column seam of " << tile;
        EXPECT_TRUE(row) << "no bridge crosses a row seam of " << tile;
    }
    // The bars fit the size, alone and together; their bridge does not.
    const std::vector<int32_t>& bars = scene.oversize[1];
    EXPECT_EQ(layout.box(bars[0]).width, kSeamSize);
    EXPECT_EQ(layout.box(bars[1]).x, layout.box(bars[0]).x);
    EXPECT_GT(bridgeBox(layout, bars[0], bars[1], kSeamDistance).width, kSeamSize);

    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource merge = layout.selection(scene.selected());
    const Rasters rasters{{"raw", &raw}, {"merge", &merge}};
    const RefineObjectsParameters parameters =
        defaults().maximumObjectSizePx(kSeamSize).addAction(mergeAction("merge", kSeamDistance));
    const Tagged reference = run(layout, parameters, rasters, kWholeLevel);
    expectMergedScene(reference, scene, {});
    for (const int32_t tile : kTileSizes) {
        expectSameRun(reference, run(layout, parameters, rasters, tile), scene, std::to_string(tile) + "-pixel tiles");
    }
}

// The same with the continuity criterion on and bright gaps, but for the one
// dark column between the dark pair, which stays apart at every tile size.
TEST(RefineObjects, MergeWithContinuityTilingInvariantAtThreeSizes) {
    const MergeScene scene = mergeSeamScene();
    const Layout& layout = scene.layout;
    // Both gap-2 pairs lie over seams: the dark one's gap is columns 256 and 257,
    // the bright one's rows 256 and 257.
    const std::vector<int32_t>& bright = scene.bright;
    EXPECT_EQ(layout.box(scene.dark[0]).x + layout.box(scene.dark[0]).width, 256);
    EXPECT_EQ(layout.box(scene.dark[1]).x, 258);
    EXPECT_EQ(layout.box(bright[0]).y + layout.box(bright[0]).height, 256);
    EXPECT_EQ(layout.box(bright[1]).y, 258);

    const Rect64 dark = layout.box(scene.dark[0]);
    const auto source = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32},
        [layout, dark](int, int64_t x, int64_t y) { return continuityPixel(layout, dark, x, y); });
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource merge = layout.selection(scene.selected());
    const Rasters rasters{{"raw", &raw}, {"merge", &merge}};
    const auto with = [&](double fraction, int32_t tile) {
        const PipelineSpec spec =
            specOf(defaults()
                       .maximumObjectSizePx(kSeamSize)
                       .addAction(mergeAction("merge", kSeamDistance).minimumBridgeIntensityFraction(fraction)));
        Tagged result;
        result.objects = ts::runWithRasters(source, spec, tile, rasters, 4, &result.provenance, &result.joinKeys,
                                            &result.counts, nullptr, &result.provenanceLists);
        return result;
    };
    const Tagged reference = with(kSeamFraction, kWholeLevel);
    expectMergedScene(reference, scene, scene.dark);
    EXPECT_EQ(countListed(reference, anchorsOf(layout, bright)), 1) << "the bright pair merges";
    // The criterion is what keeps the dark pair apart.
    expectMergedScene(with(0.0, kWholeLevel), scene, {});
    for (const int32_t tile : kTileSizes) {
        expectSameRun(reference, with(kSeamFraction, tile), scene, std::to_string(tile) + "-pixel tiles");
    }
}

TEST(RefineObjects, MergeAndSplitTilingInvariantAtThreeSizes) {
    const MergeScene scene = mergeSeamScene();
    const Layout& layout = scene.layout;
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource merge = layout.selection(scene.selected());
    const Rasters rasters{{"raw", &raw}, {"merge", &merge}};
    const RefineObjectsParameters parameters =
        defaults()
            .maximumObjectSizePx(kSeamSize)
            .addAction(splitAction("merge").mergeDistancePx(kSeamDistance).maximumNeckRatio(0.85));
    const Tagged reference = run(layout, parameters, rasters, kWholeLevel);
    // The chain sees the groups' masks: every pair of discs is in two again.
    for (const std::vector<int32_t>& group : scene.groups) {
        if (group.size() == 2) {
            EXPECT_EQ(countDerived(reference, layout, group), 2) << "shape " << group[0];
        }
    }
    EXPECT_EQ(reference.counts.oversize, 4);
    expectMerged(reference, scene.mergedCount(), "reference");
    for (const int32_t tile : kTileSizes) {
        expectSameRun(reference, run(layout, parameters, rasters, tile), scene, std::to_string(tile) + "-pixel tiles");
    }
}

// A merged object belongs to the run that holds its mask's first pixel, wherever
// its members' own anchors are.
TEST(RefineObjects, RestrictionAdmitsAGroupWhereItsFirstPixelIs) {
    const Layout layout = pairLayout(3);
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource pair = layout.selection({0, 1});
    const Rasters rasters{{"raw", &raw}, {"pair", &pair}};
    const RefineObjectsParameters parameters = defaults().addAction(mergeAction("pair", 3));
    const int64_t area = areaOf(layout, 0) + areaOf(layout, 1) + bridgeArea(layout, 0, 1, 3);
    // The mask's first pixel is the top of the left disc, (40, 32); the right
    // disc, columns 52 to 68, has its own anchor at (60, 32).
    ASSERT_EQ(layout.anchor(0), packed(40, 32));
    ASSERT_EQ(layout.anchor(1), packed(60, 32));
    ASSERT_EQ(layout.box(1).x, 52);
    for (const int32_t tile : {256, 32}) {
        const auto restricted = [&](const Rect64& roi) {
            PipelineSpec spec = specOf(parameters);
            spec.restrictTo(roi);
            Tagged result;
            result.objects = ts::runWithRasters(layout.scene(), spec, tile, rasters, 4, &result.provenance,
                                                &result.joinKeys, &result.counts, nullptr, &result.provenanceLists);
            return result;
        };
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Tagged holdsFirst = restricted(Rect64{0, 0, 50, 80});
        ASSERT_EQ(holdsFirst.objects.size(), 1u) << label;
        expectObjectAt(holdsFirst, layout, 60, 40, area, {0, 1}, label);
        expectMerged(holdsFirst, 1, label);
        const Tagged holdsSecond = restricted(Rect64{52, 0, 48, 80});
        EXPECT_TRUE(holdsSecond.objects.empty()) << label;
        expectMerged(holdsSecond, 0, label);
    }
}

TEST(RefineObjects, OversizeKeptLeavesAsOneObject) {
    const SeamScene scene = seamScene();
    const Layout& layout = scene.layout;
    SeamRasters rasters(scene);
    const int64_t anchor = layout.anchor(scene.bar);
    for (const int32_t tile : {64, 100, 257, kWholeLevel}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        // Kept: one object, the bar's pixels, tagged by its raw anchor.
        const Tagged kept = run(layout, seamParameters(OversizeObjects::Keep), rasters.all(), tile);
        const int32_t i = objectAnchoredAt(kept.objects, anchor);
        ASSERT_GE(i, 0) << label;
        EXPECT_EQ(countTagged(kept, anchor), 1) << label;
        EXPECT_EQ(kept.provenance[static_cast<size_t>(i)], anchor) << label;
        EXPECT_EQ(measurement(kept.objects[static_cast<size_t>(i)], "area"), 90.0 * 6.0) << label;
        EXPECT_EQ(kept.objects[static_cast<size_t>(i)].geometry().ringCount(), 1) << label;
        // Merged across the 64 and 100 seams under its raw anchor with bit 62
        // set, a key no other object's (a first pixel's corner) reaches.
        if (tile == 64 || tile == 100) {
            const int64_t key = kept.joinKeys[static_cast<size_t>(i)];
            EXPECT_EQ(key, anchor | (int64_t(1) << 62)) << label;
            EXPECT_EQ(std::count(kept.joinKeys.begin(), kept.joinKeys.end(), key), 1) << label;
        }
        // Dropped: nothing of it.
        const Tagged dropped = run(layout, seamParameters(OversizeObjects::Drop), rasters.all(), tile);
        EXPECT_EQ(countTagged(dropped, anchor), 0) << label;
        EXPECT_LT(objectAnchoredAt(dropped.objects, anchor), 0) << label;
        // Fail: the run fails, naming the bar.
        const std::string message =
            failureOf([&] { run(layout, seamParameters(OversizeObjects::Fail), rasters.all(), tile); });
        EXPECT_TRUE(contains(message, "(20, 20)") && contains(message, "90 x 6")) << label << ": " << message;
    }
}

TEST(RefineObjects, RestrictionKeepsPiecesAnchoredInsideTheRoi) {
    // The standard clump's pieces are anchored at the tops of its discs,
    // (80, 28) and (98, 28); its raw anchor is (80, 28).
    const Layout layout = standardLayout();
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource clumps = layout.selection({kClump});
    const Rasters rasters{{"raw", &raw}, {"clumps", &clumps}};
    const RefineObjectsParameters parameters = defaults().addAction(splitAction("clumps"));
    const Tagged whole = run(layout, parameters, rasters);
    const int32_t left = objectAnchoredAt(whole.objects, packed(80, 28));
    const int32_t right = objectAnchoredAt(whole.objects, packed(98, 28));
    ASSERT_GE(left, 0);
    ASSERT_GE(right, 0);
    // The clump reaches across the ROIs' shared edge at x = 90, or the test
    // proves nothing.
    ASSERT_LT(layout.box(kClump).x, 90);
    ASSERT_GT(layout.box(kClump).x + layout.box(kClump).width, 90);

    // The ROI holding the raw anchor and the left piece's, and the one holding
    // only the right piece's; each as a rectangle and as a polygon.
    const Rect64 rois[] = {{0, 0, 90, 100}, {90, 0, 70, 100}};
    for (const Rect64& roi : rois) {
        std::vector<ObjectRecord> expected;
        for (const ObjectRecord& object : whole.objects) {
            const Point64 a = object.geometry().anchor();
            if (a.x >= roi.x && a.x < roi.x + roi.width && a.y >= roi.y && a.y < roi.y + roi.height) {
                expected.push_back(object);
            }
        }
        const Point64 corners[] = {{roi.x, roi.y},
                                   {roi.x + roi.width, roi.y},
                                   {roi.x + roi.width, roi.y + roi.height},
                                   {roi.x, roi.y + roi.height}};
        Polygon polygon;
        polygon.addRing(corners, 4, false);
        for (const bool asPolygon : {false, true}) {
            PipelineSpec spec = specOf(parameters);
            if (asPolygon) {
                spec.restrictToPolygon(polygon);
            } else {
                spec.restrictTo(roi);
            }
            for (const int32_t tile : {256, 32}) {
                const std::string label = "ROI at x = " + std::to_string(roi.x) + (asPolygon ? ", polygon" : ", rect") +
                                          ", " + std::to_string(tile) + "-pixel tiles";
                std::vector<int64_t> provenance;
                const std::vector<ObjectRecord> restricted =
                    ts::runWithRasters(layout.scene(), spec, tile, rasters, 4, &provenance);
                // The pieces kept are those anchored inside, each as the
                // whole-image run refined it on the clump's whole pixel set.
                ts::expectSameObjects(expected, restricted, label);
                const bool holdsLeft = roi.x == 0;
                EXPECT_EQ(objectAnchoredAt(restricted, packed(80, 28)) >= 0, holdsLeft) << label;
                EXPECT_EQ(objectAnchoredAt(restricted, packed(98, 28)) >= 0, !holdsLeft) << label;
                EXPECT_EQ(std::count(provenance.begin(), provenance.end(), layout.anchor(kClump)), 1) << label;
            }
        }
    }
}

namespace {

// A raw layer segmented at level 0 and refined at level 1 (level-0 pixels per
// level-1 pixel: 2). Each pair is a clump A, selected for splitting, and a
// neighbour B whose first level-0 pixel is the top-left level-0 pixel of A's
// first level-1 pixel: B's level-0 anchor is the level-0 corner of a level-1
// pixel the raster gives to A. B reaches that pixel through a one-pixel spur
// that the level-1 raster, sampling each level-1 pixel at its level-0 pixel
// (2x + 1, 2y + 1), shows as a line along A's top row; B touches A at level 1
// across the seam before column cx.
struct FinerPair {
    // A's left disc centre at level 1.
    int64_t cx;
    int64_t cy;
    // The shapes' indices in the level-0 layout.
    int32_t a = -1;
    int32_t b = -1;
};

enum class Neighbour { Unchanged, Junk, Oversize };

// The level-0 shapes of a pair at level-1 centre (cx, cy): A is across(cx, cy)
// at level 1; B a disc of radius 10 centred (cx - 23, cy) or, oversize, an 80 x 7
// bar ending at column cx - 13, either joined to its spur at (2cx, 2cy - 24).
void addFinerPair(std::vector<Shape>& shapes, FinerPair& pair, Neighbour neighbour) {
    const int64_t cx = pair.cx;
    const int64_t cy = pair.cy;
    Shape a;
    a.discs = {{2 * cx + 1, 2 * cy + 1, 24}, {2 * cx + 37, 2 * cy + 1, 24}};
    pair.a = static_cast<int32_t>(shapes.size());
    shapes.push_back(a);
    Shape b;
    const int64_t column = neighbour == Neighbour::Oversize ? 2 * (cx - 20) + 1 : 2 * (cx - 23) + 1;
    const int64_t bodyTop = neighbour == Neighbour::Oversize ? 2 * (cy - 3) : 2 * cy - 19;
    if (neighbour == Neighbour::Oversize) {
        b.rects.push_back(Rect64{2 * (cx - 92), 2 * (cy - 3), 160, 14});
    } else {
        b.discs.push_back(Disc{2 * (cx - 23) + 1, 2 * cy + 1, 20});
    }
    // The spur, a line along A's top row and a line down to the body.
    b.rects.push_back(Rect64{2 * cx, 2 * cy - 24, 1, 2});
    b.rects.push_back(Rect64{column, 2 * cy - 23, 2 * cx - column, 1});
    b.rects.push_back(Rect64{column, 2 * cy - 23, 1, bodyTop - (2 * cy - 23)});
    pair.b = static_cast<int32_t>(shapes.size());
    shapes.push_back(b);
}

// A raw object in two 4-connected parts at level 1, and a neighbour touching the
// first of them. At level 0 the object is two discs joined by a spur one pixel
// high on an even row, which the level-1 raster does not sample. Each object's
// anchor pixel is its own at level 1, so that its oversize count would be exact.
struct PartedPair {
    // The centre of the object's first disc at level 1; the gap between its
    // parts is columns cx + 11 to cx + 13.
    int64_t cx;
    int64_t cy;
    // The shapes' indices in the level-0 layout.
    int32_t parted = -1;
    int32_t neighbour = -1;
};

// The level-0 shapes of a parted pair: at level 1 discs of radius 10 centred
// (cx, cy) and (cx + 24, cy), and the neighbour's centred (cx, cy + 21).
void addPartedPair(std::vector<Shape>& shapes, PartedPair& pair) {
    const int64_t x = 2 * pair.cx + 1;
    const int64_t y = 2 * pair.cy + 1;
    Shape parted;
    parted.discs = {{x, y, 20}, {x + 48, y, 20}};
    parted.rects = {{x, y - 1, 48, 1}};
    pair.parted = static_cast<int32_t>(shapes.size());
    shapes.push_back(parted);
    pair.neighbour = static_cast<int32_t>(shapes.size());
    shapes.push_back(disc(x, y + 42, 20));
}

// The level-1 view of a level-0 layout: pixel (x, y) is level-0 pixel (2x + 1, 2y + 1).
int64_t finerAnchorAt(const Layout& layout, int64_t x, int64_t y) { return layout.anchorAt(2 * x + 1, 2 * y + 1); }

// A selection raster at level 1 of a level-0 layout.
ts::AnchorSource finerSelection(const Layout& layout, const std::set<int32_t>& selected) {
    return ts::AnchorSource([layout, selected](int64_t x, int64_t y) -> int64_t {
        const int32_t shape = layout.shapeAt(2 * x + 1, 2 * y + 1);
        return shape >= 0 && selected.count(shape) != 0 ? layout.anchor(shape) : -1;
    });
}

// Unchanged neighbours at the 64, 100 and 257 seams; a neighbour selected as
// junk at the 100 seam (400) and an oversize kept one at the 64 seam (320). The
// gap of each parted object lies over a seam of 64 (192), 100 (300) and 257.
struct FinerScene {
    std::vector<FinerPair> pairs = {{64, 150}, {100, 400}, {257, 560}, {400, 250}, {320, 650}};
    std::vector<Neighbour> kinds = {Neighbour::Unchanged, Neighbour::Unchanged, Neighbour::Unchanged, Neighbour::Junk,
                                    Neighbour::Oversize};
    std::vector<PartedPair> partedPairs = {{180, 64}, {288, 100}, {245, 250}};
    std::set<int32_t> clumps; // each pair's A
    std::set<int32_t> junk;
    Layout layout{1, 1, {}};
};

FinerScene finerScene() {
    FinerScene scene;
    std::vector<Shape> shapes;
    for (size_t k = 0; k < scene.pairs.size(); ++k) {
        addFinerPair(shapes, scene.pairs[k], scene.kinds[k]);
        scene.clumps.insert(scene.pairs[k].a);
        if (scene.kinds[k] == Neighbour::Junk) {
            scene.junk.insert(scene.pairs[k].b);
        }
    }
    for (PartedPair& pair : scene.partedPairs) {
        addPartedPair(shapes, pair);
    }
    scene.layout = Layout(2 * kSeamSide, 2 * kSeamSide, std::move(shapes));
    return scene;
}

Tagged runFiner(const Layout& layout, const RefineObjectsParameters& parameters, const Rasters& rasters,
                int32_t tileSize) {
    const Layout copy = layout;
    const auto scene =
        ts::makeSyntheticScene({{2 * kSeamSide, 2 * kSeamSide, 0, 0}, {kSeamSide, kSeamSide, 0, 0}},
                               {slideio::DataType::DT_Float32},
                               [copy](int, int64_t x, int64_t y) { return copy.pixel(2 * x + 1, 2 * y + 1); });
    PipelineSpec spec = specOf(parameters);
    spec.analysisLevel(1);
    Tagged result;
    result.objects = ts::runWithRasters(scene, spec, tileSize, rasters, 4, &result.provenance, &result.joinKeys,
                                        &result.counts, nullptr, &result.provenanceLists);
    return result;
}

// Expects every object of @p run joined across a seam to carry the key the
// contract gives it: a member of @p oversize its raw anchor with bit 62 set; the
// parts of an object or mask left whole, whose tags are in @p inParts, the first
// pixel of them all; any other object its own first pixel.
void expectFinerKeys(const Tagged& run, const Layout& layout, const std::vector<int32_t>& oversize,
                     const std::set<std::vector<int64_t>>& inParts, const std::string& label) {
    const std::vector<int64_t> oversizeAnchors = anchorsOf(layout, oversize);
    const auto firstPixel = [&run](size_t i) {
        const Point64 first = run.objects[i].geometry().anchor();
        return packed(first.x, first.y);
    };
    int32_t joined = 0;
    int32_t joinedParts = 0;
    for (size_t i = 0; i < run.objects.size(); ++i) {
        if (run.joinKeys[i] == 0) {
            continue;
        }
        ++joined;
        const std::vector<int64_t>& tags = run.provenanceLists[i];
        int64_t key = firstPixel(i);
        if (tags.size() == 1 &&
            std::find(oversizeAnchors.begin(), oversizeAnchors.end(), tags[0]) != oversizeAnchors.end()) {
            key = tags[0] | (int64_t(1) << 62);
        } else if (inParts.count(tags) != 0) {
            for (size_t j = 0; j < run.objects.size(); ++j) {
                key = run.provenanceLists[j] == tags ? std::min(key, firstPixel(j)) : key;
            }
            joinedParts += key != firstPixel(i) ? 1 : 0;
        }
        EXPECT_EQ(run.joinKeys[i], key) << label << ": the object first at " << firstPixel(i);
    }
    EXPECT_GT(joined, 0) << label;
    if (!inParts.empty()) {
        EXPECT_GT(joinedParts, 0) << label << ": no later part crosses a seam";
    }
}

} // namespace

TEST(RefineObjects, TilingInvariantWhenRawLayerIsFiner) {
    const FinerScene scene = finerScene();
    const std::vector<FinerPair>& pairs = scene.pairs;
    const std::vector<Neighbour>& kinds = scene.kinds;
    const Layout& layout = scene.layout;
    // Each B is anchored at the level-0 corner of A's first level-1 pixel,
    // which the level-1 raster gives to A.
    for (const FinerPair& pair : pairs) {
        ASSERT_EQ(layout.anchor(pair.b), packed(2 * pair.cx, 2 * pair.cy - 24)) << pair.cx;
        ASSERT_EQ(finerAnchorAt(layout, pair.cx, pair.cy - 12), layout.anchor(pair.a)) << pair.cx;
        ASSERT_EQ(finerAnchorAt(layout, pair.cx - 1, pair.cy - 12), layout.anchor(pair.b)) << pair.cx;
    }
    // Each parted object is one at level 0 and two discs at level 1, the anchor
    // pixels of it and its neighbour their own there.
    std::vector<int32_t> parted;
    std::set<std::vector<int64_t>> inParts;
    for (const PartedPair& pair : scene.partedPairs) {
        parted.push_back(pair.parted);
        inParts.insert({layout.anchor(pair.parted)});
        ASSERT_EQ(layout.shapeAt(2 * pair.cx + 24, 2 * pair.cy), pair.parted) << "the spur, " << pair.cx;
        for (int64_t y = pair.cy - 10; y <= pair.cy + 10; ++y) {
            for (int64_t x = pair.cx + 11; x <= pair.cx + 13; ++x) {
                ASSERT_EQ(finerAnchorAt(layout, x, y), -1) << x << ", " << y;
            }
        }
        for (const int32_t s : {pair.parted, pair.neighbour}) {
            const int64_t anchor = layout.anchor(s);
            const int64_t x = (anchor & ((int64_t(1) << 31) - 1)) / 2;
            ASSERT_EQ(finerAnchorAt(layout, x, (anchor >> 31) / 2), anchor) << pair.cx;
        }
    }
    ts::AnchorSource raw([layout](int64_t x, int64_t y) { return finerAnchorAt(layout, x, y); });
    ts::AnchorSource junkRaster = finerSelection(layout, scene.junk);
    ts::AnchorSource clumpsRaster = finerSelection(layout, scene.clumps);
    const Rasters rasters{{"raw", &raw}, {"junk", &junkRaster}, {"clumps", &clumpsRaster}};
    const RefineObjectsParameters parameters = seamParameters(OversizeObjects::Keep);

    Tagged reference;
    const std::string failure = failureOf([&] { reference = runFiner(layout, parameters, rasters, kWholeLevel); });
    ASSERT_TRUE(failure.empty()) << "single tile: " << failure;
    // Each A in two, each unchanged and oversize B whole, the junk B removed:
    // an object selected when any of its pixels, not its anchor's, holds it.
    for (size_t k = 0; k < pairs.size(); ++k) {
        EXPECT_EQ(countTagged(reference, layout.anchor(pairs[k].a)), 2) << pairs[k].cx;
        EXPECT_EQ(countTagged(reference, layout.anchor(pairs[k].b)), kinds[k] == Neighbour::Junk ? 0 : 1)
            << pairs[k].cx;
    }
    // Each parted object, in no selection, leaves as its two parts.
    for (const int32_t s : parted) {
        EXPECT_EQ(countTagged(reference, layout.anchor(s)), 2) << "parted " << s;
    }
    EXPECT_EQ(reference.objects.size(), 2 * pairs.size() + pairs.size() - 1 + 3 * parted.size());
    for (const int32_t tile : kTileSizes) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        Tagged tiled;
        const std::string message = failureOf([&] { tiled = runFiner(layout, parameters, rasters, tile); });
        EXPECT_TRUE(message.empty()) << label << ": " << message;
        if (!message.empty()) {
            continue;
        }
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        // The tags are the level-0 raw anchors.
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
        expectFinerKeys(tiled, layout, {pairs.back().b}, inParts, label);
        for (size_t k = 0; k < pairs.size(); ++k) {
            EXPECT_EQ(countTagged(tiled, layout.anchor(pairs[k].a)), 2) << label << ", " << pairs[k].cx;
            EXPECT_EQ(countTagged(tiled, layout.anchor(pairs[k].b)), kinds[k] == Neighbour::Junk ? 0 : 1)
                << label << ", " << pairs[k].cx;
        }
    }
}

// The same scene with the clumps and their neighbours, which touch them, merged,
// and the parted objects with theirs; alone and before the split. A clump's
// neighbour is anchored at a pixel that is the clump's at this level.
TEST(RefineObjects, MergeTilingInvariantWhenRawLayerIsFiner) {
    const FinerScene scene = finerScene();
    const Layout& layout = scene.layout;
    std::set<int32_t> selected = scene.clumps;
    for (const FinerPair& pair : scene.pairs) {
        selected.insert(pair.b);
    }
    for (const PartedPair& pair : scene.partedPairs) {
        selected.insert({pair.parted, pair.neighbour});
    }
    ts::AnchorSource raw([layout](int64_t x, int64_t y) { return finerAnchorAt(layout, x, y); });
    ts::AnchorSource junk = finerSelection(layout, scene.junk);
    ts::AnchorSource clumps = finerSelection(layout, selected);
    const Rasters rasters{{"raw", &raw}, {"junk", &junk}, {"clumps", &clumps}};
    for (const bool split : {false, true}) {
        const std::string variant = split ? "merge and split" : "merge";
        const RefineAction action =
            split ? splitAction("clumps").mergeDistancePx(0).maximumNeckRatio(0.85).minimumPieceAreaPx(30)
                  : mergeAction("clumps", 0);
        const RefineObjectsParameters parameters =
            defaults().addAction(RefineAction().select("junk")).addAction(action);
        const Tagged reference = runFiner(layout, parameters, rasters, kWholeLevel);
        // The junk neighbour is removed first, the bar and its clump are oversize
        // together, the other three pairs and the three parted ones merge.
        expectCounts(reference, 1, 0, 2, variant);
        expectMerged(reference, 3 + 3, variant);
        std::set<std::vector<int64_t>> inParts;
        for (const PartedPair& pair : scene.partedPairs) {
            const std::vector<int64_t> both = anchorsOf(layout, {pair.parted, pair.neighbour});
            const std::string label = variant + ", parted " + std::to_string(pair.cx);
            if (split) {
                // Both parts reached the chain: each is a piece, as the neighbour is.
                EXPECT_EQ(countListed(reference, {layout.anchor(pair.parted)}), 2) << label;
                EXPECT_EQ(countListed(reference, {layout.anchor(pair.neighbour)}), 1) << label;
            } else {
                // The mask in its two parts, the far one with the whole group's tags.
                inParts.insert(both);
                EXPECT_EQ(countListed(reference, both), 2) << label;
                const int32_t first = objectHolding(reference, 2 * pair.cx, 2 * pair.cy);
                const int32_t second = objectHolding(reference, 2 * pair.cx + 48, 2 * pair.cy);
                ASSERT_GE(first, 0) << label;
                ASSERT_GE(second, 0) << label;
                EXPECT_NE(first, second) << label;
                EXPECT_EQ(objectHolding(reference, 2 * pair.cx, 2 * pair.cy + 42), first) << label;
            }
        }
        const std::vector<int32_t> oversize{scene.pairs.back().a, scene.pairs.back().b};
        for (const int32_t tile : kTileSizes) {
            const std::string label = variant + ", " + std::to_string(tile) + "-pixel tiles";
            const Tagged tiled = runFiner(layout, parameters, rasters, tile);
            ts::expectSameObjects(reference.objects, tiled.objects, label);
            EXPECT_EQ(tiled.provenanceLists, reference.provenanceLists) << label;
            expectCounts(tiled, 1, 0, 2, label);
            expectMerged(tiled, 3 + 3, label);
            expectFinerKeys(tiled, layout, oversize, inParts, label);
        }
    }
}
