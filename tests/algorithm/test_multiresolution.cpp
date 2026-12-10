// Requirements: UR-SEG-9, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <pipeline/detail/pipeline_impl.hpp>
#include <pipeline/detail/run_plan.hpp>
#include <segment/detail/region_graph.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <slideio/slideio/scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "segment.multiresolution";

std::string jsonOf(const OperationParameters& parameters) {
    std::string text(static_cast<size_t>(parameters.toJson(nullptr, 0)) + 1, '\0');
    parameters.toJson(&text[0], static_cast<int32_t>(text.size()));
    text.resize(text.size() - 1);
    return text;
}

bool sameHalo(const Halo& a, const Halo& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// Parameters valid with AuxiliaryRaster, so a test changes one thing.
MultiresolutionParameters auxiliary() {
    MultiresolutionParameters p;
    p.partitionSource(PartitionSource::AuxiliaryRaster).auxiliaryName("anchors").seedScalePx(10);
    return p;
}

// The message of the InvalidArgumentError @p make throws; empty if none.
template <typename F>
std::string messageOf(F make) {
    try {
        make();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return {};
}

} // namespace

TEST(Multiresolution, DefaultsAndDeclarations) {
    const OperationPtr op = makeMultiresolutionSegmentation(MultiresolutionParameters());
    ASSERT_NE(op, nullptr);
    EXPECT_STREQ(op->name(), kName);
    EXPECT_EQ(op->arity(), ChannelArity::Joint);
    EXPECT_TRUE(op->requiresUniformTypes());
    EXPECT_TRUE(op->supportedTypes() == DataTypeSet()
                                            .add(DataType::Byte)
                                            .add(DataType::Int8)
                                            .add(DataType::UInt16)
                                            .add(DataType::Int16));
    EXPECT_TRUE(sameHalo(op->halo(), Halo::uniform(130)));
    EXPECT_EQ(op->outputType(DataType::Byte), DataType::Int32);
    EXPECT_EQ(op->outputPlaneCount(1), 1);
    EXPECT_EQ(op->outputPlaneCount(3), 1);
    EXPECT_EQ(op->outputPlaneCount(4), 1);
    EXPECT_TRUE(op->producesObjects());
    EXPECT_TRUE(op->needsGlobalContext());
    EXPECT_FALSE(op->objectsAreEightConnected());
    EXPECT_EQ(op->workingSetBytesPerLevelPixel(), 352);
    EXPECT_EQ(op->workingSetBytesPerTile(), 16384);
    EXPECT_EQ(op->accumulatedStateBytes(3), 4096);

    const OperationPtr aux = makeMultiresolutionSegmentation(auxiliary());
    EXPECT_TRUE(sameHalo(aux->halo(), Halo::uniform(1)));

    // The halo follows the spacing: 2 * spacing + 2, up to the largest spacing.
    EXPECT_TRUE(sameHalo(makeMultiresolutionSegmentation(MultiresolutionParameters().maximumMarkerSpacingPx(5))->halo(),
                         Halo::uniform(12)));
    EXPECT_TRUE(sameHalo(
        makeMultiresolutionSegmentation(MultiresolutionParameters().maximumMarkerSpacingPx(536870911))->halo(),
        Halo::uniform(1073741824)));
}

TEST(Multiresolution, AccumulatedStateGrowsWithTheSeeds) {
    // seedsIn(A) = (ceil(sqrt(A)) / s + 2)^2 seeds of 512 bytes each.
    const OperationPtr op = makeMultiresolutionSegmentation(MultiresolutionParameters().seedScalePx(8));
    EXPECT_EQ(op->accumulatedStateBytesOver(0, 3), 0);
    EXPECT_EQ(op->accumulatedStateBytesOver(-5, 3), 0);
    EXPECT_EQ(op->accumulatedStateBytesOver(1, 3), 4 * 512);
    EXPECT_EQ(op->accumulatedStateBytesOver(10000, 3), 14 * 14 * 512);
    EXPECT_EQ(op->accumulatedStateBytesOver(10001, 3), 14 * 14 * 512); // ceil(sqrt) is 101
    EXPECT_EQ(op->accumulatedStateBytesOver(104 * 104 + 1, 3), 15 * 15 * 512);

    // Seed scale 0 (derived later) counts as 1.
    const OperationPtr derived = makeMultiresolutionSegmentation(MultiresolutionParameters());
    EXPECT_EQ(derived->accumulatedStateBytesOver(100, 1), 12 * 12 * 512);

    // AuxiliaryRaster declares twice the lattice's figure.
    const OperationPtr aux = makeMultiresolutionSegmentation(auxiliary());
    EXPECT_EQ(aux->accumulatedStateBytesOver(10000, 1), 2 * 12 * 12 * 512);

    // Saturates rather than overflows, and never decreases.
    const int64_t big = std::numeric_limits<int64_t>::max();
    EXPECT_EQ(derived->accumulatedStateBytesOver(big, 1), big);
    EXPECT_EQ(aux->accumulatedStateBytesOver(big, 1), big);
    int64_t previous = 0;
    for (int64_t pixels : {int64_t{1}, int64_t{63}, int64_t{64}, int64_t{65}, int64_t{1} << 20, int64_t{1} << 40,
                           int64_t{1} << 62, big - 1, big}) {
        const int64_t bytes = op->accumulatedStateBytesOver(pixels, 1);
        EXPECT_GE(bytes, previous) << pixels;
        previous = bytes;
    }
}

TEST(Multiresolution, TypedAndNamedBagsAreEqual) {
    const double weights[] = {0.5, 0.25, 0.25};
    const OperationPtr typed =
        makeMultiresolutionSegmentation(MultiresolutionParameters()
                                            .scale(30.0)
                                            .colourWeight(0.7)
                                            .compactnessWeight(0.25)
                                            .bandWeights(weights, 3)
                                            .partitionSource(PartitionSource::AuxiliaryRaster)
                                            .auxiliaryName("anchors")
                                            .seedScalePx(12)
                                            .maximumMarkerSpacingPx(40)
                                            .minimumRegionSizePx(20)
                                            .measurements(MeasurementSelection().add(MeasurementKind::Area))
                                            .targetLayer("regions"));
    const OperationPtr named = OperationCatalog::instance().create(kName, typed->parameters());
    EXPECT_EQ(jsonOf(typed->parameters()), jsonOf(named->parameters()));
    EXPECT_EQ(typed->parameters().count(), 11);
    double buffer[4] = {};
    EXPECT_EQ(named->parameters().getDoubleArray("bandWeights", buffer, 4), 3);
    EXPECT_EQ(buffer[0], 0.5);
    EXPECT_STREQ(named->parameters().getString("partitionSource", ""), "AuxiliaryRaster");

    // The defaults: every key but targetLayer and bandWeights.
    const OperationPtr defaults = makeMultiresolutionSegmentation(MultiresolutionParameters());
    EXPECT_EQ(jsonOf(defaults->parameters()),
              jsonOf(OperationCatalog::instance().create(kName, OperationParameters())->parameters()));
    const OperationParameters& bag = defaults->parameters();
    EXPECT_EQ(bag.count(), 9);
    double value = 0.0;
    EXPECT_TRUE(bag.getDouble("scale", value) && value == 50.0);
    EXPECT_TRUE(bag.getDouble("colourWeight", value) && value == 0.9);
    EXPECT_TRUE(bag.getDouble("compactnessWeight", value) && value == 0.5);
    EXPECT_STREQ(bag.getString("partitionSource", ""), "InternalWatershed");
    EXPECT_STREQ(bag.getString("auxiliaryName", "absent"), "");
    int64_t integer = -1;
    EXPECT_TRUE(bag.getInt("seedScalePx", integer) && integer == 0);
    EXPECT_TRUE(bag.getInt("maximumMarkerSpacingPx", integer) && integer == 64);
    EXPECT_TRUE(bag.getInt("minimumRegionSizePx", integer) && integer == 0);
    EXPECT_STRNE(bag.getString("measurements", ""), "");
    EXPECT_STREQ(bag.getString("targetLayer", "absent"), "absent");
    EXPECT_EQ(bag.getDoubleArray("bandWeights", nullptr, 0), 0);
    EXPECT_EQ(bag.count(), 9);

    // Clearing the weights leaves the key out again.
    const OperationPtr cleared =
        makeMultiresolutionSegmentation(MultiresolutionParameters().bandWeights(weights, 3).bandWeights(nullptr, 0));
    EXPECT_EQ(cleared->parameters().count(), 9);
}

TEST(Multiresolution, Rejections) {
    const auto make = [](const MultiresolutionParameters& p) { return makeMultiresolutionSegmentation(p); };
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    EXPECT_THROW(make(MultiresolutionParameters().scale(nan)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().scale(inf)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().scale(0.0)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().scale(-1.0)), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { make(MultiresolutionParameters().scale(0.0)); }).find("'scale'"), std::string::npos);

    EXPECT_THROW(make(MultiresolutionParameters().colourWeight(-0.1)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().colourWeight(1.1)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().colourWeight(nan)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().compactnessWeight(-0.1)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().compactnessWeight(1.1)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().compactnessWeight(nan)), InvalidArgumentError);
    EXPECT_NO_THROW(make(MultiresolutionParameters().colourWeight(0.0).compactnessWeight(1.0)));
    EXPECT_NO_THROW(make(MultiresolutionParameters().colourWeight(1.0).compactnessWeight(0.0)));

    const double withNan[] = {1.0, nan};
    const double negative[] = {1.0, -0.5};
    const double zeros[] = {0.0, 0.0, 0.0};
    const double oneZero[] = {0.0, 1.0};
    EXPECT_THROW(make(MultiresolutionParameters().bandWeights(withNan, 2)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().bandWeights(negative, 2)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().bandWeights(zeros, 3)), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { make(MultiresolutionParameters().bandWeights(zeros, 3)); }).find("'bandWeights'"),
              std::string::npos);
    EXPECT_NO_THROW(make(MultiresolutionParameters().bandWeights(oneZero, 2)));
    EXPECT_THROW(MultiresolutionParameters().bandWeights(nullptr, 2), InvalidArgumentError);
    EXPECT_THROW(MultiresolutionParameters().bandWeights(negative, -1), InvalidArgumentError);

    EXPECT_THROW(make(MultiresolutionParameters().partitionSource(static_cast<PartitionSource>(7))),
                 InvalidArgumentError);

    EXPECT_THROW(make(auxiliary().auxiliaryName("")), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { make(auxiliary().auxiliaryName("")); }).find("'auxiliaryName'"), std::string::npos);
    EXPECT_THROW(MultiresolutionParameters().auxiliaryName(nullptr), InvalidArgumentError);
    EXPECT_THROW(MultiresolutionParameters().targetLayer(nullptr), InvalidArgumentError);

    EXPECT_THROW(make(MultiresolutionParameters().seedScalePx(-1)), InvalidArgumentError);
    EXPECT_THROW(make(auxiliary().seedScalePx(0)), InvalidArgumentError);
    const std::string zeroScale = messageOf([&] { make(auxiliary().seedScalePx(0)); });
    EXPECT_NE(zeroScale.find("'seedScalePx'"), std::string::npos) << zeroScale;
    EXPECT_NE(zeroScale.find("AuxiliaryRaster"), std::string::npos) << zeroScale;
    EXPECT_THROW(make(MultiresolutionParameters().maximumMarkerSpacingPx(16).seedScalePx(17)), InvalidArgumentError);
    EXPECT_NO_THROW(make(MultiresolutionParameters().maximumMarkerSpacingPx(16).seedScalePx(16)));

    EXPECT_THROW(make(MultiresolutionParameters().maximumMarkerSpacingPx(0)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().maximumMarkerSpacingPx(536870912)), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { make(MultiresolutionParameters().maximumMarkerSpacingPx(0)); })
                  .find("'maximumMarkerSpacingPx'"),
              std::string::npos);

    EXPECT_THROW(make(MultiresolutionParameters().minimumRegionSizePx(-1)), InvalidArgumentError);
    EXPECT_THROW(make(MultiresolutionParameters().seedScalePx(10).minimumRegionSizePx(5)), InvalidArgumentError);
    const std::string below = messageOf([&] { make(MultiresolutionParameters().seedScalePx(10).minimumRegionSizePx(5)); });
    EXPECT_NE(below.find("minimumRegionSizePx 5 is below seedScalePx 10"), std::string::npos) << below;
    // With the seed scale derived, the check waits for validate().
    EXPECT_NO_THROW(make(MultiresolutionParameters().minimumRegionSizePx(5)));
    EXPECT_NO_THROW(make(MultiresolutionParameters().seedScalePx(10).minimumRegionSizePx(10)));

    // Moved-from parameters are refused by the setters and the factory.
    MultiresolutionParameters source;
    MultiresolutionParameters target(std::move(source));
    EXPECT_THROW(source.scale(1.0), InvalidArgumentError);  // NOLINT(bugprone-use-after-move)
    EXPECT_THROW(make(source), InvalidArgumentError);       // NOLINT(bugprone-use-after-move)
    source = target;
    EXPECT_NO_THROW(make(source));

    // The plane count: one to four, and one weight per plane when weights are given.
    const OperationPtr op = make(MultiresolutionParameters());
    EXPECT_THROW(op->outputPlaneCount(0), InvalidArgumentError);
    EXPECT_THROW(op->outputPlaneCount(5), InvalidArgumentError);
    const double three[] = {0.5, 0.25, 0.25};
    const OperationPtr weighted = make(MultiresolutionParameters().bandWeights(three, 3));
    EXPECT_THROW(weighted->outputPlaneCount(2), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { weighted->outputPlaneCount(2); }).find("'bandWeights'"), std::string::npos);
    EXPECT_EQ(weighted->outputPlaneCount(3), 1);
}

TEST(Multiresolution, NamedBagRejectsUnknownKeyAndWrongType) {
    OperationParameters misspelt;
    misspelt.setDouble("scal", 20.0);
    const std::string unknown = messageOf([&] { OperationCatalog::instance().create(kName, misspelt); });
    EXPECT_NE(unknown.find("scal"), std::string::npos) << unknown;

    OperationParameters wrongType;
    wrongType.setString("seedScalePx", "10");
    const std::string typed = messageOf([&] { OperationCatalog::instance().create(kName, wrongType); });
    EXPECT_NE(typed.find("seedScalePx"), std::string::npos) << typed;

    OperationParameters badSource;
    badSource.setString("partitionSource", "LocalMaxima");
    EXPECT_THROW(OperationCatalog::instance().create(kName, badSource), InvalidArgumentError);

    OperationParameters badMeasurements;
    badMeasurements.setString("measurements", "Volume");
    EXPECT_THROW(OperationCatalog::instance().create(kName, badMeasurements), InvalidArgumentError);
}

TEST(Multiresolution, Registered) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_TRUE(catalog.isRegistered(kName));
    EXPECT_GT(std::string(catalog.correctnessReference(kName)).size(), 0u);
    EXPECT_GT(std::string(catalog.complexityNote(kName)).size(), 0u);
    EXPECT_TRUE(catalog.create(kName, OperationParameters())->needsGlobalContext());
}

namespace {

// The four blocks' colours, top-left, top-right, bottom-left, bottom-right,
// over three planes; one plane takes kBlockSingle.
constexpr double kBlockColours[4][3] = {{200, 30, 30}, {30, 200, 30}, {30, 30, 200}, {180, 180, 40}};
constexpr double kBlockSingle[4] = {200, 30, 120, 180};

int blockOf(int64_t width, int64_t height, int64_t x, int64_t y) {
    return (x < width / 2 ? 0 : 1) + (y < height / 2 ? 0 : 2);
}

// Four constant blocks, the quadrants split at width / 2 and height / 2,
// coloured from kBlockColours (kBlockSingle with one plane), each sample
// passed through @p map when given.
std::shared_ptr<slideio::Scene> mosaicScene(int64_t width, int64_t height, std::vector<slideio::DataType> types,
                                            double (*map)(double) = nullptr) {
    const bool single = types.size() == 1;
    return ts::makeSyntheticScene({{width, height, 0, 0}}, std::move(types),
                                  [width, height, single, map](int channel, int64_t x, int64_t y) {
                                      const int block = blockOf(width, height, x, y);
                                      const double value =
                                          single ? kBlockSingle[block] : kBlockColours[block][channel];
                                      return map != nullptr ? map(value) : value;
                                  });
}

const std::vector<slideio::DataType> kRgb = {slideio::DataType::DT_Byte, slideio::DataType::DT_Byte,
                                             slideio::DataType::DT_Byte};

MultiresolutionParameters parametersFor(int32_t seedScale, double scale) {
    MultiresolutionParameters p;
    p.seedScalePx(seedScale).maximumMarkerSpacingPx(32).scale(scale);
    return p;
}

PipelineSpec specOf(const MultiresolutionParameters& parameters) {
    PipelineSpec spec;
    spec.then(makeMultiresolutionSegmentation(parameters));
    return spec;
}

double measurement(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m) ? m.value() : std::numeric_limits<double>::quiet_NaN();
}

double area(const ObjectRecord& record) { return measurement(record, "area"); }

std::vector<Point64> ringOf(const Polygon& polygon, int32_t ring) {
    std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
    return points;
}

// The staircase: 100 steps of 20 x 20 pixels over 200 x 200, value
// (x / 20 + y / 20) * 10.
std::shared_ptr<slideio::Scene> staircaseScene() {
    return ts::makeSyntheticScene({{200, 200, 0, 0}}, {slideio::DataType::DT_Byte}, [](int, int64_t x, int64_t y) {
        return static_cast<double>((x / 20 + y / 20) * 10);
    });
}

// The operation's own message when a run at 4 workers fails: the run reports
// the InvalidArgumentError the operation throws as its failure's cause. Empty
// if the run succeeds.
std::string runMessage(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec, int32_t tile) {
    try {
        ts::runEagerObjects(scene, spec, tile, 4);
    } catch (const ProcessorError& e) {
        return e.cause() != nullptr && e.cause()[0] != '\0' ? e.cause() : e.what();
    }
    return {};
}

} // namespace

TEST(Multiresolution, MosaicGivesOneRegionPerBlock) {
    const auto scene = mosaicScene(240, 200, kRgb);
    const ts::EagerRun run = ts::runEagerAll(scene, specOf(parametersFor(10, 100.0)), 64, 4);
    ASSERT_EQ(run.objects.size(), 4u);
    std::vector<double> reds;
    for (const ObjectRecord& object : run.objects) {
        EXPECT_EQ(area(object), 12000.0);
        reds.push_back(measurement(object, "intensity.0.mean"));
    }
    // Each object's red mean is a block's red, one object per block.
    std::vector<double> expected = {kBlockColours[0][0], kBlockColours[1][0], kBlockColours[2][0],
                                    kBlockColours[3][0]};
    std::sort(reds.begin(), reds.end());
    std::sort(expected.begin(), expected.end());
    for (size_t i = 0; i < 4; ++i) {
        EXPECT_NEAR(reds[i], expected[i], 1e-9) << i;
    }
    ASSERT_EQ(run.raster.width, 240);
    ASSERT_EQ(run.raster.height, 200);
    int64_t zeros = 0;
    for (int64_t y = 0; y < 200; ++y) {
        for (int64_t x = 0; x < 240; ++x) {
            zeros += run.raster.at(0, x, y) == 0.0 ? 1 : 0;
        }
    }
    EXPECT_EQ(zeros, 0);
}

TEST(Multiresolution, TilingInvariantAtThreeSizes) {
    const auto scene = mosaicScene(237, 203, kRgb); // blocks split at 118 and 101
    const PipelineSpec spec = specOf(parametersFor(10, 100.0));
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(scene, spec, 64, 4);
    EXPECT_EQ(reference.size(), 4u);
    for (const int32_t tile : {100, 257}) {
        ts::expectSameObjects(reference, ts::runEagerObjects(scene, spec, tile, 4),
                              std::to_string(tile) + "-pixel tiles");
    }
}

TEST(Multiresolution, TilingInvariantOnTexture) {
    // The staircase plus noise in [0, 40) from a fixed-seed generator, filled
    // in row order, so the gradient varies everywhere and the flood's order
    // matters at every pixel.
    constexpr int64_t kWidth = 237;
    constexpr int64_t kHeight = 203;
    auto noise = std::make_shared<std::vector<int>>(static_cast<size_t>(kWidth * kHeight));
    // generator() % 40 rather than a distribution, whose output the standard
    // leaves to the implementation: every compiler builds the same image.
    std::mt19937 generator(7);
    for (int& value : *noise) {
        value = static_cast<int>(generator() % 40);
    }
    // Read only once filled, so the scene's concurrent reads are safe.
    const auto scene = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, [noise](int, int64_t x, int64_t y) {
            if (x < 0 || y < 0 || x >= kWidth || y >= kHeight) {
                return 0.0;
            }
            return static_cast<double>((x / 20 + y / 20) * 10 + (*noise)[static_cast<size_t>(y * kWidth + x)]);
        });
    const PipelineSpec spec = specOf(parametersFor(10, 30.0));
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(scene, spec, 64, 4);
    EXPECT_GT(reference.size(), 4u);
    for (const int32_t tile : {100, 257}) {
        ts::expectSameObjects(reference, ts::runEagerObjects(scene, spec, tile, 4),
                              std::to_string(tile) + "-pixel tiles");
    }
    ts::expectSameObjects(reference, ts::runEagerObjects(scene, spec, 64, 1), "1 worker");
}

TEST(Multiresolution, WorkerCountDoesNotChangeTheResult) {
    const auto scene = mosaicScene(240, 200, kRgb);
    const PipelineSpec spec = specOf(parametersFor(10, 100.0));
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(scene, spec, 64, 1);
    EXPECT_EQ(reference.size(), 4u);
    for (const int32_t workers : {4, 8}) {
        ts::expectSameObjects(reference, ts::runEagerObjects(scene, spec, 64, workers),
                              std::to_string(workers) + " workers");
    }
}

TEST(Multiresolution, ScaleIsMonotone) {
    const auto scene = staircaseScene();
    std::vector<size_t> counts;
    for (const double scale : {2.0, 8.0, 30.0, 120.0, 1000.0}) {
        counts.push_back(ts::runEagerObjects(scene, specOf(parametersFor(10, scale)), 64, 4).size());
    }
    for (size_t i = 1; i < counts.size(); ++i) {
        EXPECT_LE(counts[i], counts[i - 1]) << i;
    }
    EXPECT_GT(counts.front(), counts.back());
}

TEST(Multiresolution, NoMergeIsRejected) {
    // The staircase moved 6 pixels left, so that its steps' edges fall between
    // the seeds' cells: every cell is then 10 x 10 (6 or 14 wide at the
    // borders) and every merge of two cells has a fusion factor above 0. On the
    // staircase itself the steps' edges lie on lattice lines and cut the cells
    // 6 and 14 wide inside the level, and a 6 x 14 cell merging with the
    // 14 x 14 one beside it is more compact than the two (fusion factor below
    // 0), so it merges at every scale.
    const auto shifted = ts::makeSyntheticScene({{200, 200, 0, 0}}, {slideio::DataType::DT_Byte},
                                                [](int, int64_t x, int64_t y) {
                                                    return static_cast<double>(((x + 14) / 20 + (y + 14) / 20) * 10);
                                                });
    const std::string message = runMessage(shifted, specOf(parametersFor(10, 1e-6)), 64);
    EXPECT_NE(message.find("no seeds merged"), std::string::npos) << message;
    // Both values, as UR-SEG-9 requires.
    EXPECT_NE(message.find("at scale 1e-06 with seedScalePx 10:"), std::string::npos) << message;
}

TEST(Multiresolution, WalledSeedsStayBounded) {
    // Square rings at Chebyshev distance exactly 3 around four lattice points,
    // 0 at even x + y and 255 at odd, on a flat 128: each walls its seed in, so
    // an unbounded flood would claim the pixel between them, (48, 48), from an
    // unwalled lattice point 48 away. Bounded (balls of radius 32), only the
    // walled seeds reach it, and the run completes.
    const auto scene =
        ts::makeSyntheticScene({{128, 128, 0, 0}}, {slideio::DataType::DT_Byte}, [](int, int64_t x, int64_t y) {
            const int64_t centres[4][2] = {{32, 32}, {64, 32}, {32, 64}, {64, 64}};
            for (const auto& c : centres) {
                if (std::max(std::abs(x - c[0]), std::abs(y - c[1])) == 3) {
                    return (x + y) % 2 == 0 ? 0.0 : 255.0;
                }
            }
            return 128.0;
        });
    MultiresolutionParameters p;
    p.seedScalePx(32).maximumMarkerSpacingPx(32);
    const PipelineSpec spec = specOf(p);
    std::vector<ObjectRecord> objects;
    ASSERT_NO_THROW(objects = ts::runEagerObjects(scene, spec, 64, 4));
    EXPECT_GE(objects.size(), 1u);
    ts::expectSameObjects(objects, ts::runEagerObjects(scene, spec, 257, 4), "257-pixel tiles");

    // One tile holds the level, so the raster's labels name regions. (48, 48)
    // lies in the region of the walled seed at (32, 32), the smallest key of
    // the four walled seeds that reach it at equal cost and distance, and that
    // region is not the flat corner's, which (0, 0) seeds.
    const ts::EagerRun run = ts::runEagerAll(scene, spec, 257, 4);
    EXPECT_NE(run.raster.at(0, 48, 48), 0.0);
    EXPECT_EQ(run.raster.at(0, 48, 48), run.raster.at(0, 32, 32));
    EXPECT_NE(run.raster.at(0, 32, 32), run.raster.at(0, 8, 8));
}

TEST(Multiresolution, RestrictedRunDropsSeedsOutsideTheRegion) {
    const auto scene = mosaicScene(240, 200, kRgb);
    PipelineSpec spec = specOf(parametersFor(10, 100.0));
    const Point64 corners[] = {{20, 20}, {140, 20}, {140, 120}, {20, 120}};
    Polygon rectangle;
    rectangle.addRing(corners, 4, false);
    spec.restrictToPolygon(rectangle);
    std::vector<ObjectRecord> objects;
    ASSERT_NO_THROW(objects = ts::runEagerObjects(scene, spec, 64, 4));
    ASSERT_FALSE(objects.empty());
    // Every object within the rectangle widened by one seed scale, 10.
    bool covered[4] = {};
    for (const ObjectRecord& object : objects) {
        const Rect64 box = object.boundingBox();
        EXPECT_GE(box.x, 10) << box.x;
        EXPECT_GE(box.y, 10) << box.y;
        EXPECT_LE(box.x + box.width, 150) << box.x << " + " << box.width;
        EXPECT_LE(box.y + box.height, 130) << box.y << " + " << box.height;
        const double red = measurement(object, "intensity.0.mean");
        const double green = measurement(object, "intensity.1.mean");
        for (int b = 0; b < 4; ++b) {
            covered[b] = covered[b] || (red == kBlockColours[b][0] && green == kBlockColours[b][1]);
        }
    }
    // The rectangle meets every block, split at x = 120 and y = 100.
    for (int b = 0; b < 4; ++b) {
        EXPECT_TRUE(covered[b]) << b;
    }
}

TEST(Multiresolution, SingleSeedLevelIsOneRegion) {
    const auto scene = ts::makeSyntheticScene({{8, 6, 0, 0}}, {slideio::DataType::DT_Byte},
                                              [](int, int64_t, int64_t) { return 90.0; });
    MultiresolutionParameters p;
    p.seedScalePx(10).maximumMarkerSpacingPx(10);
    std::vector<ObjectRecord> objects;
    ASSERT_NO_THROW(objects = ts::runEagerObjects(scene, specOf(p), 64, 4));
    ASSERT_EQ(objects.size(), 1u);
    EXPECT_EQ(area(objects[0]), 48.0);
}

TEST(Multiresolution, SignedTypesGiveTheBytePartition) {
    const PipelineSpec spec = specOf(parametersFor(10, 100.0));
    const auto byPosition = [](std::vector<ObjectRecord> objects) {
        std::sort(objects.begin(), objects.end(), [](const ObjectRecord& a, const ObjectRecord& b) {
            const Rect64 p = a.boundingBox();
            const Rect64 q = b.boundingBox();
            return p.y != q.y ? p.y < q.y : p.x < q.x;
        });
        return objects;
    };
    const std::vector<ObjectRecord> bytes =
        byPosition(ts::runEagerObjects(mosaicScene(240, 200, kRgb), spec, 64, 4));
    ASSERT_EQ(bytes.size(), 4u);
    const std::vector<slideio::DataType> int16(3, slideio::DataType::DT_Int16);
    const std::vector<slideio::DataType> int8(3, slideio::DataType::DT_Int8);
    const std::vector<std::pair<std::string, std::vector<ObjectRecord>>> runs = {
        {"Int16", byPosition(ts::runEagerObjects(
                      mosaicScene(240, 200, int16, [](double v) { return v - 100.0; }), spec, 64, 4))},
        {"Int8", byPosition(ts::runEagerObjects(
                     mosaicScene(240, 200, int8, [](double v) { return std::floor(v / 2.0) - 60.0; }), spec, 64,
                     4))}};
    for (const auto& run : runs) {
        ASSERT_EQ(run.second.size(), 4u) << run.first;
        for (size_t i = 0; i < 4; ++i) {
            const Polygon& expected = bytes[i].geometry();
            const Polygon& actual = run.second[i].geometry();
            EXPECT_EQ(area(run.second[i]), area(bytes[i])) << run.first << " " << i;
            ASSERT_EQ(actual.ringCount(), expected.ringCount()) << run.first << " " << i;
            for (int32_t r = 0; r < expected.ringCount(); ++r) {
                EXPECT_EQ(ringOf(actual, r), ringOf(expected, r)) << run.first << " " << i << " ring " << r;
            }
        }
    }
}

TEST(Multiresolution, ZeroBandWeightIgnoresTheBand) {
    // Two 60 x 60 blocks side by side, equal in planes 0 and 1, different in plane 2.
    const auto scene = ts::makeSyntheticScene({{120, 60, 0, 0}}, kRgb, [](int channel, int64_t x, int64_t) {
        if (channel < 2) {
            return 100.0;
        }
        return x < 60 ? 50.0 : 200.0;
    });
    const double ignore[] = {1.0, 1.0, 0.0};
    const double every[] = {1.0, 1.0, 1.0};
    EXPECT_EQ(ts::runEagerObjects(scene, specOf(parametersFor(10, 100.0).bandWeights(ignore, 3)), 64, 4).size(),
              1u);
    EXPECT_EQ(ts::runEagerObjects(scene, specOf(parametersFor(10, 100.0).bandWeights(every, 3)), 64, 4).size(),
              2u);
}

TEST(Multiresolution, FloatInputIsRefusedByValidation) {
    const auto scene = ts::makeSyntheticScene({{64, 64, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [](int, int64_t x, int64_t) { return static_cast<double>(x); });
    const Configuration config =
        ConfigurationBuilder().tileSize(64, 64).tileSizeFromSlide(false).workerCount(1).build();
    Pipeline pipeline(scene, config, specOf(parametersFor(10, 100.0)));
    pipeline.bindLayer("objects", ts::objectsLayer());
    try {
        pipeline.validate();
        ADD_FAILURE() << "validate() accepted a Float32 scene";
    } catch (const UnsupportedDataTypeError& e) {
        EXPECT_NE(std::string(e.what()).find(kName), std::string::npos) << e.what();
    }
}

namespace {

// The reference image: the mosaic over 120 x 80 (blocks split at x = 60 and
// y = 40) with a 20 x 20 patch of (120, 120, 120) inside block 0, placed off
// the 10-pixel lattice so the cells it crosses are mixed.
constexpr int64_t kRefWidth = 120;
constexpr int64_t kRefHeight = 80;

double referenceSample(int channel, int64_t x, int64_t y) {
    if (x >= 15 && x < 35 && y >= 15 && y < 35) {
        return 120.0;
    }
    return kBlockColours[blockOf(kRefWidth, kRefHeight, x, y)][channel];
}

std::shared_ptr<slideio::Scene> referenceScene() {
    return ts::makeSyntheticScene({{kRefWidth, kRefHeight, 0, 0}}, kRgb, [](int channel, int64_t x, int64_t y) {
        return x < 0 || y < 0 || x >= kRefWidth || y >= kRefHeight ? 0.0 : referenceSample(channel, x, y);
    });
}

// The reference image as level 1 of a two-level pyramid, so a run at level 1
// has scale 2: every level is served from the same function of level pixels,
// so level 1 is the reference image, and level 0, which a run at level 1 never
// reads, holds the same image in its top-left quarter over zeros.
std::shared_ptr<slideio::Scene> referencePyramidScene() {
    return ts::makeSyntheticScene({{2 * kRefWidth, 2 * kRefHeight, 0, 0}, {kRefWidth, kRefHeight, 0, 0}}, kRgb,
                                  [](int channel, int64_t x, int64_t y) {
                                      return x < 0 || y < 0 || x >= kRefWidth || y >= kRefHeight
                                                 ? 0.0
                                                 : referenceSample(channel, x, y);
                                  });
}

// The supplied partition: the 10-pixel lattice cells, keyed (y / 10) * 1000 + x / 10.
int64_t cellKey(int64_t x, int64_t y) { return (y / 10) * 1000 + x / 10; }

// The test's own region growing over the cells of the reference image, after
// RegionGraph.BruteForceReference: every iteration rebuilds every region's
// exact aggregates, perimeter (sides facing another region or the level's
// edge), bounding box and shared lengths from the image's pixels, then merges
// the mutual best pairs whose fusion factor is below scale^2 (best partner:
// least factor, ties to the smaller key), until nothing merges. A region is
// named by its smallest cell key. Only fusionFactor, which
// RegionGraph.FusionFactorByHand pins, comes from the module. Returns the
// final regions, in key order.
std::vector<detail::RegionNode> referenceRegions(double scale) {
    namespace sd = slideio::processor::detail;
    sd::GrowthWeights w{};
    w.scale = scale;
    w.colourWeight = 0.9;
    w.compactnessWeight = 0.5;
    w.bands = 3;
    for (double& weight : w.bandWeights) {
        weight = 1.0;
    }
    std::map<int64_t, int64_t> label; // cell key -> region key
    for (int64_t y = 0; y < kRefHeight; y += 10) {
        for (int64_t x = 0; x < kRefWidth; x += 10) {
            label[cellKey(x, y)] = cellKey(x, y);
        }
    }
    const auto regionAt = [&](int64_t x, int64_t y) -> int64_t {
        if (x < 0 || y < 0 || x >= kRefWidth || y >= kRefHeight) {
            return -1;
        }
        return label.at(cellKey(x, y));
    };
    for (;;) {
        std::map<int64_t, sd::RegionNode> regions;
        std::map<std::pair<int64_t, int64_t>, int64_t> shared; // a's pixel edges facing b
        for (int64_t y = 0; y < kRefHeight; ++y) {
            for (int64_t x = 0; x < kRefWidth; ++x) {
                const int64_t own = regionAt(x, y);
                sd::RegionNode& r = regions[own];
                r.key = own;
                ++r.pixels;
                for (int c = 0; c < 3; ++c) {
                    const auto v = static_cast<int64_t>(referenceSample(c, x, y));
                    r.sum[c] += v;
                    r.sumOfSquares[c] += v * v;
                }
                r.minX = std::min(r.minX, x);
                r.minY = std::min(r.minY, y);
                r.maxX = std::max(r.maxX, x);
                r.maxY = std::max(r.maxY, y);
                const int64_t nx[4] = {x - 1, x + 1, x, x};
                const int64_t ny[4] = {y, y, y - 1, y + 1};
                for (int k = 0; k < 4; ++k) {
                    const int64_t other = regionAt(nx[k], ny[k]);
                    if (other != own) {
                        ++r.perimeter;
                        if (other >= 0) {
                            ++shared[{own, other}];
                        }
                    }
                }
            }
        }
        std::map<int64_t, std::pair<double, int64_t>> best;
        for (const auto& entry : shared) {
            const int64_t a = entry.first.first;
            const int64_t b = entry.first.second;
            const double f = sd::fusionFactor(regions[a], regions[b], entry.second, w);
            const auto it = best.find(a);
            if (it == best.end() || f < it->second.first || (f == it->second.first && b < it->second.second)) {
                best[a] = {f, b};
            }
        }
        std::map<int64_t, int64_t> rename;
        for (const auto& entry : best) {
            const int64_t a = entry.first;
            const int64_t b = entry.second.second;
            if (a < b && best[b].second == a && entry.second.first < w.scale * w.scale) {
                rename[b] = a;
            }
        }
        if (rename.empty()) {
            std::vector<sd::RegionNode> finals;
            for (const auto& entry : regions) {
                finals.push_back(entry.second);
            }
            return finals;
        }
        for (auto& entry : label) {
            const auto it = rename.find(entry.second);
            if (it != rename.end()) {
                entry.second = it->second;
            }
        }
    }
}

// The final regions' pixel counts, sorted.
std::vector<int64_t> referenceRegionSizes(double scale) {
    std::vector<int64_t> sizes;
    for (const detail::RegionNode& r : referenceRegions(scale)) {
        sizes.push_back(r.pixels);
    }
    std::sort(sizes.begin(), sizes.end());
    return sizes;
}

// The objects' areas, sorted; each must be a whole pixel count.
std::vector<int64_t> sortedAreas(const std::vector<ObjectRecord>& objects) {
    std::vector<int64_t> areas;
    for (const ObjectRecord& object : objects) {
        areas.push_back(static_cast<int64_t>(area(object)));
        EXPECT_EQ(static_cast<double>(areas.back()), area(object));
    }
    std::sort(areas.begin(), areas.end());
    return areas;
}

// The operation's own message when a run at tile 64 with @p anchors bound
// fails: the run reports the error the operation throws (an
// InvalidArgumentError) as its TileError's cause. Empty if the run succeeds.
std::string anchoredRunMessage(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                               TileRasterSource& anchors) {
    try {
        ts::runWithAnchors(scene, spec, 64, anchors);
    } catch (const ProcessorError& e) {
        return e.cause()[0] != '\0' ? e.cause() : e.what();
    }
    return {};
}

} // namespace

TEST(Multiresolution, ShapeMeasurementsEqualTheMergeTerms) {
    // The merge evaluates l / sqrt(n) and l / (2 (w + h)) per region in level pixels;
    // the finish step records perimeter / sqrt(area) and perimeter / the box's
    // perimeter from the level-0 rings. With holes kept and no simplification they
    // are the same numbers at an integral level scale s, which multiplies the
    // perimeter and the box by s and the area by s^2, seam-merged regions included:
    // at level 0 (s = 1) and at level 1 of the pyramid (s = 2), where the rings and
    // the box are scaled by region_emit.
    ts::AnchorSource cells([](int64_t x, int64_t y) { return cellKey(x, y); });
    for (const int32_t level : {0, 1}) {
        const auto scene = level == 0 ? referenceScene() : referencePyramidScene();
        const double s = level == 0 ? 1.0 : 2.0;
        for (const double scale : {30.0, 300.0}) {
            SCOPED_TRACE("level " + std::to_string(level) + ", scale " + std::to_string(scale));
            std::vector<std::array<double, 3>> expected;
            for (const detail::RegionNode& r : referenceRegions(scale)) {
                const double n = static_cast<double>(r.pixels);
                const double l = static_cast<double>(r.perimeter);
                const double b = 2.0 * static_cast<double>(r.maxX - r.minX + 1 + r.maxY - r.minY + 1);
                expected.push_back({n * s * s, l / std::sqrt(n), l / b});
            }
            PipelineSpec spec = specOf(auxiliary().scale(scale));
            spec.analysisLevel(level);
            std::vector<std::array<double, 3>> got;
            for (const ObjectRecord& o : ts::runWithAnchors(scene, spec, 64, cells)) {
                got.push_back({measurement(o, "area"), measurement(o, "compactness"), measurement(o, "smoothness")});
            }
            std::sort(expected.begin(), expected.end());
            std::sort(got.begin(), got.end());
            ASSERT_EQ(got.size(), expected.size());
            for (size_t i = 0; i < got.size(); ++i) {
                EXPECT_EQ(got[i][0], expected[i][0]) << i;
                EXPECT_NEAR(got[i][1], expected[i][1], 1e-9 * expected[i][1]) << i;
                EXPECT_NEAR(got[i][2], expected[i][2], 1e-9 * expected[i][2]) << i;
            }
        }
    }
}

TEST(Multiresolution, SuppliedPartitionMatchesThePublishedDefinition) {
    const auto scene = referenceScene();
    ts::AnchorSource cells([](int64_t x, int64_t y) { return cellKey(x, y); });
    std::vector<size_t> counts;
    for (const double scale : {30.0, 300.0}) {
        SCOPED_TRACE(scale);
        const std::vector<int64_t> reference = referenceRegionSizes(scale);
        const std::vector<ObjectRecord> objects =
            ts::runWithAnchors(scene, specOf(auxiliary().scale(scale)), 64, cells);
        EXPECT_EQ(objects.size(), reference.size());
        EXPECT_EQ(sortedAreas(objects), reference);
        counts.push_back(reference.size());
    }
    // Both scales merge, the larger more.
    EXPECT_LT(counts[0], 96u);
    EXPECT_LT(counts[1], counts[0]);
}

TEST(Multiresolution, SuppliedPartitionWithNoMergeIsLegal) {
    const auto scene = mosaicScene(40, 40, kRgb);
    ts::AnchorSource quadrants([](int64_t x, int64_t y) { return (y / 20) * 2 + x / 20; });
    std::vector<ObjectRecord> objects;
    ASSERT_NO_THROW(objects = ts::runWithAnchors(scene, specOf(auxiliary().scale(1.0)), 64, quadrants));
    ASSERT_EQ(objects.size(), 4u);
    for (const ObjectRecord& object : objects) {
        EXPECT_EQ(area(object), 400.0);
    }
}

TEST(Multiresolution, FinerPartitionThanDeclaredIsRejected) {
    ts::AnchorSource pixels([](int64_t x, int64_t y) { return y * 4096 + x; });
    const std::string message = anchoredRunMessage(referenceScene(), specOf(auxiliary().seedScalePx(10)), pixels);
    // The distinct-seed check runs before the edge budget is counted.
    EXPECT_EQ(message.find("denser than seedScalePx"), std::string::npos) << message;
    const size_t at = message.find("finer than seedScalePx");
    ASSERT_NE(at, std::string::npos) << message;
    // The realised and the declared seed counts.
    const size_t first = message.find_first_of("0123456789", at);
    ASSERT_NE(first, std::string::npos) << message;
    const size_t gap = message.find_first_not_of("0123456789", first);
    ASSERT_NE(gap, std::string::npos) << message;
    EXPECT_NE(message.find_first_of("0123456789", gap), std::string::npos) << message;
}

TEST(Multiresolution, ScatteredPartitionDenserThanDeclaredIsRejected) {
    // A 64 x 64 one-plane Byte scene at tile 64, seed scale 10: the halo'd rect
    // declares 2 * (ceil(66 / 10) + 1)^2 = 128 seeds, so at most 384 edges. A
    // two-key checkerboard has one distinct edge however its keys alternate, so
    // the keys here are a hash of the pixel into 100 values: within the seed
    // count, but scattered so most of the 4950 pairs touch somewhere.
    const auto scene = ts::makeSyntheticScene({{64, 64, 0, 0}}, {slideio::DataType::DT_Byte},
                                              [](int, int64_t x, int64_t y) { return double((x * 7 + y * 3) % 256); });
    ts::AnchorSource scattered([](int64_t x, int64_t y) {
        uint64_t h = static_cast<uint64_t>(x + 1000) * 0x9E3779B97F4A7C15ull ^
                     static_cast<uint64_t>(y + 1000) * 0xC2B2AE3D27D4EB4Full;
        h ^= h >> 29;
        return static_cast<int64_t>(h % 100);
    });
    const std::string message = anchoredRunMessage(scene, specOf(auxiliary().seedScalePx(10)), scattered);
    const size_t at = message.find("denser than seedScalePx");
    ASSERT_NE(at, std::string::npos) << message;
    // The tile's edges and the declared bound.
    const size_t first = message.find_first_of("0123456789", at);
    ASSERT_NE(first, std::string::npos) << message;
    const size_t gap = message.find_first_not_of("0123456789", first);
    ASSERT_NE(gap, std::string::npos) << message;
    EXPECT_NE(message.find_first_of("0123456789", gap), std::string::npos) << message;
}

TEST(Multiresolution, MissingAuxiliaryThrows) {
    // No raster bound: the run reports the operation's InvalidArgumentError as its cause.
    const std::string message = runMessage(referenceScene(), specOf(auxiliary()), 64);
    EXPECT_NE(message.find(kName), std::string::npos) << message;
    EXPECT_NE(message.find("auxiliaryName"), std::string::npos) << message;
    EXPECT_NE(message.find("names no bound raster"), std::string::npos) << message;
    EXPECT_EQ(message.find("anchors"), std::string::npos) << message; // the name, a value, is not named
}

TEST(Multiresolution, SuppliedPartitionTilingInvariant) {
    const auto scene = referenceScene();
    ts::AnchorSource cells([](int64_t x, int64_t y) { return cellKey(x, y); });
    const PipelineSpec spec = specOf(auxiliary().scale(30.0));
    const std::vector<ObjectRecord> reference = ts::runWithAnchors(scene, spec, 64, cells);
    EXPECT_GT(reference.size(), 1u);
    for (const int32_t tile : {100, 257}) {
        ts::expectSameObjects(reference, ts::runWithAnchors(scene, spec, tile, cells),
                              std::to_string(tile) + "-pixel tiles");
    }
}

TEST(Multiresolution, ThinEdgeTileAcceptsADeclaredDensityPartition) {
    // 201 pixels wide at tile 200: the last tile column is one pixel wide, its
    // halo'd rect 3 x 202, crossing two cell columns of twenty cells each, 40
    // seeds at exactly the declared density. An area bound,
    // 2 * (ceil(sqrt(606)) / 10 + 2)^2 = 32, would refuse it; the rect's
    // lattice count, 2 * (ceil(3 / 10) + 1) * (ceil(202 / 10) + 1) = 88, holds it.
    const auto scene = mosaicScene(201, 200, kRgb);
    ts::AnchorSource cells([](int64_t x, int64_t y) { return cellKey(x, y); });
    const PipelineSpec spec = specOf(auxiliary().seedScalePx(10).scale(30.0));
    std::vector<ObjectRecord> objects;
    ASSERT_NO_THROW(objects = ts::runWithAnchors(scene, spec, 200, cells));
    EXPECT_GE(objects.size(), 1u);
    ts::expectSameObjects(ts::runWithAnchors(scene, spec, 256, cells), objects, "one 256-pixel tile");
}

namespace {

class Collector : public ObjectSink {
public:
    void emit(const ObjectRecord& record) override {
        std::lock_guard<std::mutex> lock(mutex_);
        records_.push_back(record);
    }
    void flush() override {}
    int64_t emittedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(records_.size());
    }
    std::vector<ObjectRecord> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<ObjectRecord> records = std::move(records_);
        std::sort(records.begin(), records.end(),
                  [](const ObjectRecord& a, const ObjectRecord& b) { return a.id() < b.id(); });
        return records;
    }

private:
    mutable std::mutex mutex_;
    std::vector<ObjectRecord> records_;
};

// 40 x 40 tiles divide the 240 x 200 mosaic: every halo'd tile has the
// largest tile's area, so the pixels the seed scale is resolved over are the
// plan's.
constexpr int32_t kBudgetTile = 40;
constexpr int64_t kMiB = int64_t(1) << 20;

// A pipeline over @p scene at @p tile with "objects" bound, four workers and
// a memory ceiling of @p ceiling bytes.
std::unique_ptr<Pipeline> budgeted(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                   int64_t ceiling, int32_t tile = kBudgetTile) {
    const Configuration config =
        ConfigurationBuilder().tileSize(tile, tile).tileSizeFromSlide(false).workerCount(4).build();
    auto pipeline = std::make_unique<Pipeline>(scene, config, spec);
    pipeline->bindLayer("objects", ts::objectsLayer());
    pipeline->memoryBudget(makeMemoryBudget(ceiling));
    return pipeline;
}

std::vector<ObjectRecord> runObjects(Pipeline& pipeline) {
    Collector sink;
    pipeline.runInto(sink, nullptr, CancellationToken());
    return sink.take();
}

int64_t resolvedSeedScale(const Pipeline& pipeline) {
    int64_t scale = -1;
    EXPECT_TRUE(pipeline.resolvedParameters(0).getInt("seedScalePx", scale));
    return scale;
}

// The level pixels counted once per halo'd tile that sees them, rounded up.
int64_t duplicatedPixels(int64_t levelPixels, int64_t tileWidth, int64_t tileHeight, int64_t halo) {
    const int64_t haloed = (tileWidth + 2 * halo) * (tileHeight + 2 * halo);
    return (levelPixels * haloed + tileWidth * tileHeight - 1) / (tileWidth * tileHeight);
}

// The cheap 4096 x 4096 scene: pixels are computed only when read, and
// validate() reads none.
std::shared_ptr<slideio::Scene> largeScene() {
    return ts::makeSyntheticScene({{4096, 4096, 0, 0}}, kRgb, [](int, int64_t, int64_t) { return 0.0; });
}

// One byte above the tile bytes of a spacing-4 chain over @p scene at
// 256-pixel tiles, read from a generous validation.
int64_t justAboveTheTile(const std::shared_ptr<slideio::Scene>& scene) {
    MultiresolutionParameters explicitScale;
    explicitScale.seedScalePx(4).maximumMarkerSpacingPx(4);
    const auto generous = budgeted(scene, specOf(explicitScale), int64_t(1) << 40, 256);
    generous->validate();
    return detail::PipelineAccess::plan(*generous).tileBytes + 1;
}

std::string validateMessage(Pipeline& pipeline) {
    try {
        pipeline.validate();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return {};
}

} // namespace

TEST(Multiresolution, AutomaticSeedScaleIsResolvedAndExposed) {
    const auto scene = mosaicScene(240, 200, kRgb);
    const auto pipeline = budgeted(scene, specOf(parametersFor(0, 100.0)), 64 * kMiB);
    ASSERT_NO_THROW(pipeline->validate());
    const int64_t resolved = resolvedSeedScale(*pipeline);
    EXPECT_GE(resolved, 1);
    EXPECT_LE(resolved, 32);
    int64_t spec = -1;
    ASSERT_TRUE(pipeline->spec().operationParameters(0).getInt("seedScalePx", spec));
    EXPECT_EQ(spec, 0);
    EXPECT_EQ(runObjects(*pipeline).size(), 4u);
}

TEST(Multiresolution, AutomaticSeedScaleFollowsTheCeiling) {
    const auto scene = mosaicScene(240, 200, kRgb);
    MultiresolutionParameters p;
    p.maximumMarkerSpacingPx(8).scale(100.0); // halo 18: a tile fits under 8 MiB
    std::vector<int64_t> scales;
    for (const int64_t ceiling : {8 * kMiB, 2048 * kMiB}) {
        SCOPED_TRACE(ceiling);
        const auto pipeline = budgeted(scene, specOf(p), ceiling);
        ASSERT_NO_THROW(pipeline->validate());
        const int64_t tileBytes = detail::PipelineAccess::plan(*pipeline).tileBytes;
        scales.push_back(resolvedSeedScale(*pipeline));
        const OperationPtr resolved = OperationCatalog::instance().create(kName, pipeline->resolvedParameters(0));
        const int64_t duplicated = duplicatedPixels(240 * 200, kBudgetTile, kBudgetTile, 2 * 8 + 2);
        EXPECT_LE(resolved->accumulatedStateBytesOver(duplicated, 3), ceiling - tileBytes);
    }
    ASSERT_EQ(scales.size(), 2u);
    EXPECT_GE(scales[0], scales[1]);
}

TEST(Multiresolution, ResolvedBagRoundTrips) {
    const auto scene = mosaicScene(240, 200, kRgb);
    const auto first = budgeted(scene, specOf(parametersFor(0, 100.0)), 64 * kMiB);
    first->validate();
    const OperationParameters resolvedBag = first->resolvedParameters(0);
    const std::vector<ObjectRecord> reference = runObjects(*first);
    ASSERT_FALSE(reference.empty());

    PipelineSpec again;
    again.then(OperationCatalog::instance().create(kName, resolvedBag));
    const auto second = budgeted(scene, again, 64 * kMiB);
    second->validate();
    // The resolved bag resolves nothing further.
    EXPECT_EQ(jsonOf(second->resolvedParameters(0)), jsonOf(resolvedBag));
    ts::expectSameObjects(reference, runObjects(*second), "the resolved bag");
}

TEST(Multiresolution, NoFittingSeedScaleIsRefused) {
    const auto scene = largeScene();
    MultiresolutionParameters automatic;
    automatic.maximumMarkerSpacingPx(4);
    const auto pipeline = budgeted(scene, specOf(automatic), justAboveTheTile(scene), 256);
    const std::string message = validateMessage(*pipeline);
    EXPECT_NE(message.find(kName), std::string::npos) << message;
    EXPECT_NE(message.find("no seedScalePx up to maximumMarkerSpacingPx"), std::string::npos) << message;
}

TEST(Multiresolution, ExplicitSeedScaleAboveTheBudgetIsRefused) {
    const auto scene = largeScene();
    MultiresolutionParameters explicitScale;
    explicitScale.seedScalePx(1).maximumMarkerSpacingPx(4);
    const auto pipeline = budgeted(scene, specOf(explicitScale), justAboveTheTile(scene), 256);
    const std::string message = validateMessage(*pipeline);
    const std::string named = "seedScalePx 1 needs ";
    const size_t at = message.find(named);
    ASSERT_NE(at, std::string::npos) << message;
    // The implied bytes, then the budget.
    const size_t needs = message.find_first_of("0123456789", at + named.size());
    ASSERT_EQ(needs, at + named.size()) << message;
    const size_t gap = message.find_first_not_of("0123456789", needs);
    ASSERT_NE(gap, std::string::npos) << message;
    const size_t budget = message.find("above the budget of ", gap);
    ASSERT_NE(budget, std::string::npos) << message;
    EXPECT_NE(message.find_first_of("0123456789", budget), std::string::npos) << message;
}

TEST(Multiresolution, MinimumRegionBelowResolvedSeedScaleIsRefused) {
    const auto scene = mosaicScene(240, 200, kRgb);
    {
        // The same parameters without the minimum resolve a seed scale of at least 2.
        MultiresolutionParameters unchecked;
        unchecked.maximumMarkerSpacingPx(8);
        const auto pipeline = budgeted(scene, specOf(unchecked), 8 * kMiB);
        pipeline->validate();
        ASSERT_GE(resolvedSeedScale(*pipeline), 2);
    }
    MultiresolutionParameters p;
    p.maximumMarkerSpacingPx(8).minimumRegionSizePx(1);
    const auto pipeline = budgeted(scene, specOf(p), 8 * kMiB);
    const std::string message = validateMessage(*pipeline);
    EXPECT_NE(message.find("minimumRegionSizePx 1 is below seedScalePx "), std::string::npos) << message;
    EXPECT_NE(message.find("the seed scale bounds the finest region"), std::string::npos) << message;
}

TEST(Multiresolution, AutomaticSeedScaleMatchesValidate) {
    // 64-pixel tiles do not divide 240 x 200: the edge tiles' halos count
    // pixels a whole tile's would not, and the resolved scale must still pass
    // validate()'s own check.
    const auto scene = mosaicScene(240, 200, kRgb);
    const auto automatic = budgeted(scene, specOf(parametersFor(0, 100.0)), 64 * kMiB, 64);
    ASSERT_NO_THROW(automatic->validate());
    const int64_t s = resolvedSeedScale(*automatic);
    ASSERT_GE(s, 1);

    const auto given = budgeted(scene, specOf(parametersFor(static_cast<int32_t>(s), 100.0)), 64 * kMiB, 64);
    EXPECT_NO_THROW(given->validate());
    if (s > 1) {
        const auto finer =
            budgeted(scene, specOf(parametersFor(static_cast<int32_t>(s - 1), 100.0)), 64 * kMiB, 64);
        const std::string message = validateMessage(*finer);
        EXPECT_NE(message.find("accumulated state"), std::string::npos) << message;
    }
}
