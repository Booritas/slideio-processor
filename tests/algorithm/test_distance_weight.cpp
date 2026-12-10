// Requirements: UR-PIX-7, UR-QA-2, UR-ALG-6, UR-SEG-11
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "pixel.distance_weight";

// The message of the InvalidArgumentError creating the operation from @p p throws; "" when none.
std::string rejection(const OperationParameters& p) {
    try {
        OperationCatalog::instance().create(kName, p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

std::string factoryRejection(int32_t maximum) {
    try {
        makeDistanceWeight(maximum);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

// The definition, directly: sample * min(maximum, the distance to the nearest
// background pixel centre), the outside of the image being background; 0 for a
// background or NaN pixel.
double bruteForce(const std::vector<double>& samples, int64_t width, int64_t height, int64_t x, int64_t y,
                  int32_t maximum) {
    const auto foreground = [&](int64_t px, int64_t py) {
        const double v = samples[static_cast<size_t>(py * width + px)];
        return v != 0.0 && !std::isnan(v);
    };
    if (!foreground(x, y)) {
        return 0.0;
    }
    double best = std::min<double>(maximum, static_cast<double>(std::min({x + 1, y + 1, width - x, height - y})));
    for (int64_t by = 0; by < height; ++by) {
        for (int64_t bx = 0; bx < width; ++bx) {
            if (!foreground(bx, by)) {
                const double dx = static_cast<double>(x - bx);
                const double dy = static_cast<double>(y - by);
                best = std::min(best, std::sqrt(dx * dx + dy * dy));
            }
        }
    }
    return samples[static_cast<size_t>(y * width + x)] * best;
}

} // namespace

TEST(DistanceWeight, EqualsPlaneTimesBruteForceDistance) {
    const int64_t width = 41;
    const int64_t height = 37;
    constexpr int32_t kMaximum = 8;
    for (DataType type : {DataType::Byte, DataType::Float32}) {
        SCOPED_TRACE(dataTypeName(type));
        std::mt19937 rng(7);
        std::vector<double> samples(static_cast<size_t>(width * height));
        for (double& v : samples) {
            const uint32_t r = rng() % 10;
            // About a fifth background; the rest values from 1 to 200, or fractions for Float32.
            v = r < 2 ? 0.0 : (type == DataType::Byte ? 1.0 + rng() % 200 : 0.25 + (rng() % 800) / 8.0);
        }
        // One large run of foreground so that some distances reach the maximum.
        for (int64_t x = 5; x < 30; ++x) {
            for (int64_t y = 8; y < 28; ++y) {
                samples[static_cast<size_t>(y * width + x)] = 3.0;
            }
        }
        const OperationPtr op = makeDistanceWeight(kMaximum);
        const ts::Image out = ts::applyDirect(*op, {type}, {0}, width, height, [&](int32_t, int64_t x, int64_t y) {
            return samples[static_cast<size_t>(y * width + x)];
        });
        ASSERT_EQ(out.types, std::vector<DataType>{DataType::Float32});
        bool reachedMaximum = false;
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const double expected = bruteForce(samples, width, height, x, y, kMaximum);
                const double actual = out.at(0, x, y);
                ASSERT_NEAR(actual, expected, 1e-5 * std::abs(expected)) << x << "," << y;
                reachedMaximum = reachedMaximum || (expected == samples[static_cast<size_t>(y * width + x)] * kMaximum);
            }
        }
        EXPECT_TRUE(reachedMaximum);
    }
}

TEST(DistanceWeight, NaNGivesZeroAndNegativeKeepsItsSign) {
    const OperationPtr op = makeDistanceWeight(4);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const ts::Image out = ts::applyDirect(*op, {DataType::Float64}, {0}, 9, 9, [&](int32_t, int64_t x, int64_t y) {
        if (x == 4 && y == 4) {
            return nan;
        }
        return -2.0;
    });
    EXPECT_EQ(out.at(0, 4, 4), 0.0);
    EXPECT_EQ(out.at(0, 4, 3), -2.0); // next to the NaN: distance 1
    EXPECT_EQ(out.at(0, 0, 0), -2.0); // the level edge is at distance 1
    EXPECT_EQ(out.at(0, 1, 1), -4.0); // two from the edges, the NaN is further
}

TEST(DistanceWeight, TiledEqualsSingleTile) {
    const auto pattern = [](int, int64_t x, int64_t y) {
        // A solid block across the tile seams of every tile size (64, 100, 257), whose distances reach the clamp.
        if (x >= 20 && x < 290 && y >= 10 && y < 250) {
            return 7.0;
        }
        const bool blob = ((x / 9 + y / 7) % 3) != 0;
        const bool speckle = (x * 31 + y * 17) % 53 == 0;
        return blob && !speckle ? 1.0 + static_cast<double>((x * 3 + y) % 50) : 0.0;
    };
    for (slideio::DataType type : {slideio::DataType::DT_Byte, slideio::DataType::DT_Float32}) {
        SCOPED_TRACE(static_cast<int>(type));
        auto scene = ts::makeSyntheticScene({{300, 260, 0, 0}}, {type}, pattern);
        PipelineSpec spec;
        spec.then(makeDistanceWeight(12));
        const ts::Image reference = ts::runEager(scene, spec, 512, 1);
        ASSERT_EQ(reference.width, 300);
        ASSERT_EQ(reference.height, 260);
        ASSERT_EQ(reference.types, std::vector<DataType>{DataType::Float32});
        for (int32_t tile : {64, 100, 257}) {
            const ts::Image tiled = ts::runEager(scene, spec, tile, 4);
            EXPECT_TRUE(tiled.planes == reference.planes) << "tile " << tile;
        }
    }
}

TEST(DistanceWeight, ParametersAndRefusals) {
    // By name: the default is 64 and the bag always holds it.
    const OperationPtr byDefault = OperationCatalog::instance().create(kName, OperationParameters());
    int64_t maximum = 0;
    EXPECT_TRUE(byDefault->parameters().getInt("maximumDistancePx", maximum));
    EXPECT_EQ(maximum, 64);
    EXPECT_EQ(byDefault->parameters().count(), 1);
    EXPECT_TRUE(detail::parametersEqual(byDefault->parameters(), makeDistanceWeight(64)->parameters()));

    OperationParameters p;
    p.setInt("maximumDistancePx", 7);
    const OperationPtr byName = OperationCatalog::instance().create(kName, p);
    EXPECT_TRUE(detail::parametersEqual(byName->parameters(), makeDistanceWeight(7)->parameters()));

    for (const OperationPtr& op : {byName, makeDistanceWeight(7)}) {
        EXPECT_STREQ(op->name(), kName);
        EXPECT_EQ(op->arity(), ChannelArity::PerChannel);
        EXPECT_FALSE(op->requiresUniformTypes());
        EXPECT_FALSE(op->producesObjects());
        const Halo halo = op->halo();
        EXPECT_EQ(halo.left, 7);
        EXPECT_EQ(halo.top, 7);
        EXPECT_EQ(halo.right, 7);
        EXPECT_EQ(halo.bottom, 7);
        for (DataType type : {DataType::Byte, DataType::UInt16, DataType::Int32, DataType::Float64}) {
            EXPECT_TRUE(op->supportedTypes().contains(type));
            EXPECT_EQ(op->outputType(type), DataType::Float32);
        }
    }

    for (int32_t bad : {0, 4097}) {
        const std::string message = factoryRejection(bad);
        EXPECT_NE(message.find("'maximumDistancePx'"), std::string::npos) << message;
        EXPECT_EQ(message.rfind(std::string(kName) + ": ", 0), 0u) << message;
        const std::string byNameMessage = rejection(OperationParameters().setInt("maximumDistancePx", bad));
        EXPECT_NE(byNameMessage.find("maximumDistancePx"), std::string::npos) << byNameMessage;
        EXPECT_NE(byNameMessage.find(kName), std::string::npos) << byNameMessage;
    }
    EXPECT_TRUE(factoryRejection(1).empty());
    EXPECT_TRUE(factoryRejection(4096).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("maximumDistancePx", 8.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setInt("maximumDistance", 8)).empty());
}
