// Requirements: UR-SEG-9, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;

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
    EXPECT_EQ(op->workingSetBytesPerLevelPixel(), 320);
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
    // seedsIn(A) = (ceil(sqrt(A)) / s + 2)^2 seeds of 384 bytes each.
    const OperationPtr op = makeMultiresolutionSegmentation(MultiresolutionParameters().seedScalePx(8));
    EXPECT_EQ(op->accumulatedStateBytesOver(0, 3), 0);
    EXPECT_EQ(op->accumulatedStateBytesOver(-5, 3), 0);
    EXPECT_EQ(op->accumulatedStateBytesOver(1, 3), 4 * 384);
    EXPECT_EQ(op->accumulatedStateBytesOver(10000, 3), 14 * 14 * 384);
    EXPECT_EQ(op->accumulatedStateBytesOver(10001, 3), 14 * 14 * 384); // ceil(sqrt) is 101
    EXPECT_EQ(op->accumulatedStateBytesOver(104 * 104 + 1, 3), 15 * 15 * 384);

    // Seed scale 0 (derived later) counts as 1.
    const OperationPtr derived = makeMultiresolutionSegmentation(MultiresolutionParameters());
    EXPECT_EQ(derived->accumulatedStateBytesOver(100, 1), 12 * 12 * 384);

    // AuxiliaryRaster declares twice the lattice's figure.
    const OperationPtr aux = makeMultiresolutionSegmentation(auxiliary());
    EXPECT_EQ(aux->accumulatedStateBytesOver(10000, 1), 2 * 12 * 12 * 384);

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

TEST(Multiresolution, AlgorithmNotYetImplemented) {
    const OperationPtr op = makeMultiresolutionSegmentation(MultiresolutionParameters());
    EXPECT_THROW(op->finalizeAccumulation(), InternalError);
    EXPECT_THROW(op->combine(*op), InternalError);
}
