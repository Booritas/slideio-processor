// Requirements: UR-PIX-13, UR-QA-2, UR-ALG-6
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "pixel.blob_response";

// The message of the InvalidArgumentError @p create throws; "" when none.
std::string rejection(const std::function<void()>& create) {
    try {
        create();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

OperationParameters bagOf(double sigmaMin, double sigmaMax, int64_t scales, const char* polarity) {
    OperationParameters p;
    p.setDouble("sigmaMinPx", sigmaMin).setDouble("sigmaMaxPx", sigmaMax).setInt("scales", scales).setString(
        "polarity", polarity);
    return p;
}

// Applies @p op to one size x size Float64 plane of @p f, so both output planes are the doubles computed.
ts::Image applyTo(const OperationPtr& op, int64_t size, const std::function<double(int64_t, int64_t)>& f) {
    return ts::applyDirect(*op, {DataType::Float64}, {0}, size, size,
                           [&](int32_t, int64_t x, int64_t y) { return f(x, y); });
}

// Keeps the source channels of the planes of the one tile written.
class ChannelSink : public RasterSink {
public:
    void writeTile(const BlockView& tile) override {
        channels.clear();
        for (int32_t p = 0; p < tile.planeCount(); ++p) {
            channels.push_back(tile.planeSourceChannel(p));
        }
        ++tiles_;
    }
    void flush() override {}
    int64_t tilesWritten() const override { return tiles_; }

    std::vector<int32_t> channels;

private:
    int64_t tiles_ = 0;
};

} // namespace

TEST(BlobResponse, FactoryEqualsNamePath) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const auto expectSame = [](const OperationPtr& byFactory, const OperationPtr& byName, int32_t halo) {
        EXPECT_TRUE(detail::parametersEqual(byFactory->parameters(), byName->parameters()));
        EXPECT_EQ(byFactory->parameters().count(), 4);
        for (const OperationPtr& op : {byFactory, byName}) {
            EXPECT_STREQ(op->name(), kName);
            EXPECT_EQ(op->arity(), ChannelArity::Joint);
            EXPECT_FALSE(op->requiresUniformTypes());
            EXPECT_FALSE(op->producesObjects());
            EXPECT_EQ(op->outputPlaneCount(1), 2);
            EXPECT_EQ(op->outputPlaneCount(3), 2);
            const Halo h = op->halo();
            EXPECT_EQ(h.left, halo);
            EXPECT_EQ(h.top, halo);
            EXPECT_EQ(h.right, halo);
            EXPECT_EQ(h.bottom, halo);
        }
    };
    expectSame(makeBlobResponse(2.0, 4.0, 3, BlobPolarity::Bright),
               catalog.create(kName, bagOf(2.0, 4.0, 3, "Bright")), 12);
    expectSame(makeBlobResponse(1.5, 2.1, 2, BlobPolarity::Dark), catalog.create(kName, bagOf(1.5, 2.1, 2, "Dark")),
               7);

    // A partial bag is completed with the defaults: 2.0, 2.0, 1, Bright.
    expectSame(makeBlobResponse(2.0, 2.0, 1, BlobPolarity::Bright), catalog.create(kName, OperationParameters()), 6);
    expectSame(makeBlobResponse(2.0, 5.0, 2, BlobPolarity::Bright),
               catalog.create(kName, OperationParameters().setDouble("sigmaMaxPx", 5.0).setInt("scales", 2)), 15);

    const OperationPtr op = catalog.create(kName, OperationParameters());
    for (int32_t i = 0; i < 11; ++i) {
        const auto type = static_cast<DataType>(i);
        EXPECT_EQ(op->supportedTypes().contains(type), type != DataType::Int64 && type != DataType::UInt64)
            << dataTypeName(type);
    }
    EXPECT_EQ(op->outputType(DataType::Byte), DataType::Float32);
    EXPECT_EQ(op->outputType(DataType::Float64), DataType::Float64);
}

TEST(BlobResponse, Refusals) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    struct Case {
        double sigmaMin;
        double sigmaMax;
        int32_t scales;
        const char* key;
    };
    const std::vector<Case> cases = {
        {0.4, 2.0, 2, "'sigmaMinPx'"},      {nan, 2.0, 2, "'sigmaMinPx'"},
        {infinity, infinity, 1, "'sigmaMinPx'"}, {2.0, 1.9, 2, "'sigmaMaxPx'"},
        {2.0, nan, 2, "'sigmaMaxPx'"},      {2.0, infinity, 2, "'sigmaMaxPx'"},
        {2.0, 2.0, 0, "'scales'"},          {2.0, 2.0, 17, "'scales'"},
        {2.0, 3.0, 1, "'sigmaMaxPx'"},      {2.0, 171.0, 2, "'sigmaMaxPx'"},
        {171.0, 171.0, 1, "'sigmaMaxPx'"},
    };
    for (const Case& c : cases) {
        const std::string direct =
            rejection([&] { makeBlobResponse(c.sigmaMin, c.sigmaMax, c.scales, BlobPolarity::Bright); });
        EXPECT_NE(direct.find(kName), std::string::npos) << c.key << ": " << direct;
        EXPECT_NE(direct.find(c.key), std::string::npos) << c.key << ": " << direct;
        // A bag holds finite values only, so the others are refused before the operation sees them.
        if (std::isfinite(c.sigmaMin) && std::isfinite(c.sigmaMax)) {
            const std::string byName = rejection([&] {
                OperationCatalog::instance().create(kName, bagOf(c.sigmaMin, c.sigmaMax, c.scales, "Bright"));
            });
            EXPECT_NE(byName.find(kName), std::string::npos) << c.key << ": " << byName;
            EXPECT_NE(byName.find(c.key), std::string::npos) << c.key << ": " << byName;
        }
    }
    // The largest kernel, 1025 samples, is accepted.
    EXPECT_TRUE(rejection([] { makeBlobResponse(2.0, 512.0 / 3.0, 2, BlobPolarity::Bright); }).empty());

    const auto byName = [](const OperationParameters& p) {
        return rejection([&] { OperationCatalog::instance().create(kName, p); });
    };
    for (const auto& [message, key] : std::vector<std::pair<std::string, std::string>>{
             {byName(bagOf(2.0, 2.0, 1, "Up")), "'polarity'"},
             {rejection([] { makeBlobResponse(2.0, 2.0, 1, static_cast<BlobPolarity>(2)); }), "'polarity'"},
             {byName(bagOf(2.0, 2.0, int64_t{1} << 40, "Bright")), "'scales'"},
             {byName(OperationParameters().setDouble("sigma", 2.0)), "'sigma'"},
             {byName(OperationParameters().setDouble("scales", 1.0)), "'scales'"}}) {
        EXPECT_NE(message.find(kName), std::string::npos) << key << ": " << message;
        EXPECT_NE(message.find(key), std::string::npos) << key << ": " << message;
    }

    // A 64-bit integer channel is refused by the pipeline's type check.
    auto scene = ts::makeSyntheticScene({{32, 32, 0, 0}}, {slideio::DataType::DT_Int64},
                                        [](int, int64_t, int64_t) { return 1.0; });
    PipelineSpec spec;
    spec.then(makeBlobResponse(2.0, 2.0, 1, BlobPolarity::Bright));
    const Configuration config =
        ConfigurationBuilder().tileSize(32, 32).tileSizeFromSlide(false).workerCount(1).build();
    Pipeline pipeline(scene, config, spec);
    EXPECT_THROW(pipeline.validate(), UnsupportedDataTypeError);
}

TEST(BlobResponse, ConstantPlaneIsExactlyZero) {
    constexpr int64_t kWidth = 200;
    constexpr int64_t kHeight = 150;
    constexpr int64_t kMargin = 12; // ceil(3 * 4)
    for (const DataType type : {DataType::Byte, DataType::UInt16, DataType::Float32}) {
        const OperationPtr op = makeBlobResponse(2.0, 4.0, 2, BlobPolarity::Bright);
        const ts::Image out = ts::applyDirect(*op, {type}, {0}, kWidth, kHeight,
                                              [](int32_t, int64_t, int64_t) { return 77.0; });
        ASSERT_EQ(out.types, (std::vector<DataType>{DataType::Float32, DataType::Float32})) << dataTypeName(type);
        for (int64_t y = kMargin; y < kHeight - kMargin; ++y) {
            for (int64_t x = kMargin; x < kWidth - kMargin; ++x) {
                ASSERT_EQ(out.at(0, x, y), 0.0) << dataTypeName(type) << " at " << x << "," << y;
                // Both scales respond 0; the smallest wins the tie.
                ASSERT_EQ(out.at(1, x, y), 2.0) << dataTypeName(type) << " at " << x << "," << y;
            }
        }
    }
}

TEST(BlobResponse, GaussianBlobPeaksAtItsOwnScale) {
    // A * exp(-r^2 / 2 s^2) with A = 100, s = 3: the response at the centre is
    // 2 A s^2 sigma^2 / (s^2 + sigma^2)^2, largest at sigma = s, where it is A / 2.
    // The kernel ends at 3 sigma and its residue goes to the centre weight, which
    // lowers the sampled response by about 4 % (47.85 here), hence the 5 %.
    constexpr int64_t kCentre = 64;
    const auto blob = [](int64_t x, int64_t y) {
        const auto r2 = static_cast<double>((x - kCentre) * (x - kCentre) + (y - kCentre) * (y - kCentre));
        return 100.0 * std::exp(-r2 / 18.0);
    };
    const ts::Image bright = applyTo(makeBlobResponse(1.5, 6.0, 5, BlobPolarity::Bright), 128, blob);
    EXPECT_NEAR(bright.at(0, kCentre, kCentre), 50.0, 2.5);
    EXPECT_EQ(bright.at(1, kCentre, kCentre), 3.0);

    // Dark polarity: one scale, since the maximum over scales of a negative response is its weakest.
    const ts::Image dark = applyTo(makeBlobResponse(3.0, 3.0, 1, BlobPolarity::Dark), 128, blob);
    EXPECT_NEAR(dark.at(0, kCentre, kCentre), -50.0, 2.5);
    EXPECT_EQ(dark.at(1, kCentre, kCentre), 3.0);
    // The same blob, dark on bright, responds to Dark as the bright one does to Bright.
    const ts::Image inverted = applyTo(makeBlobResponse(1.5, 6.0, 5, BlobPolarity::Dark), 128,
                                       [&](int64_t x, int64_t y) { return -blob(x, y); });
    EXPECT_EQ(inverted.at(0, kCentre, kCentre), bright.at(0, kCentre, kCentre));
    EXPECT_EQ(inverted.at(1, kCentre, kCentre), 3.0);
}

TEST(BlobResponse, DiscPeaksNearRadiusOverRootTwo) {
    // R = 8, so R / sqrt(2) = 5.66; the scales are 3, 4.24, 6 and 8.49.
    constexpr int64_t kCentre = 64;
    const auto inDisc = [](int64_t x, int64_t y) {
        return (x - kCentre) * (x - kCentre) + (y - kCentre) * (y - kCentre) <= 64;
    };
    const ts::Image out = applyTo(makeBlobResponse(3.0, 6.0 * std::sqrt(2.0), 4, BlobPolarity::Bright), 128,
                                  [&](int64_t x, int64_t y) { return inDisc(x, y) ? 100.0 : 0.0; });
    const double centre = out.at(0, kCentre, kCentre);
    EXPECT_NEAR(out.at(1, kCentre, kCentre), 6.0, 1e-9);
    EXPECT_GT(centre, 0.0);
    for (int64_t y = 0; y < out.height; ++y) {
        for (int64_t x = 0; x < out.width; ++x) {
            if (inDisc(x, y)) {
                ASSERT_LE(out.at(0, x, y), centre) << x << "," << y;
            }
        }
    }
}

TEST(BlobResponse, MatchesTheDirectTwoDimensionalSum) {
    // The definition written out per pixel: sigma^2 times the sum over the
    // window of (g''(dx) g(dy) + g(dx) g''(dy)) * I, both kernels scaled by the
    // Gaussian's normaliser and g'' summing to zero through its centre tap.
    constexpr int64_t kSize = 40;
    const auto pattern = [](int64_t x, int64_t y) {
        return static_cast<double>((x * 7 + y * 13 + (x * y) % 11) % 256);
    };
    const std::vector<double> sigmas{1.5, 3.0};
    const ts::Image out = applyTo(makeBlobResponse(1.5, 3.0, 2, BlobPolarity::Bright), kSize, pattern);
    for (int64_t y = 0; y < kSize; ++y) {
        for (int64_t x = 0; x < kSize; ++x) {
            double best = 0.0;
            double scale = 0.0;
            for (const double sigma : sigmas) {
                const auto r = static_cast<int64_t>(std::ceil(3.0 * sigma));
                std::vector<double> g;
                std::vector<double> g2;
                double total = 0.0;
                for (int64_t d = -r; d <= r; ++d) {
                    g.push_back(std::exp(-static_cast<double>(d * d) / (2.0 * sigma * sigma)));
                    total += g.back();
                }
                double excess = 0.0;
                for (int64_t d = -r; d <= r; ++d) {
                    double& w = g[static_cast<size_t>(d + r)];
                    w /= total;
                    g2.push_back((static_cast<double>(d * d) - sigma * sigma) / std::pow(sigma, 4.0) * w);
                    excess += g2.back();
                }
                g2[static_cast<size_t>(r)] -= excess;
                double sum = 0.0;
                for (int64_t dy = -r; dy <= r; ++dy) {
                    for (int64_t dx = -r; dx <= r; ++dx) {
                        if (x + dx < 0 || y + dy < 0 || x + dx >= kSize || y + dy >= kSize) {
                            continue; // zero beyond the level
                        }
                        const auto i = static_cast<size_t>(dx + r);
                        const auto j = static_cast<size_t>(dy + r);
                        sum += (g2[i] * g[j] + g[i] * g2[j]) * pattern(x + dx, y + dy);
                    }
                }
                const double response = -sigma * sigma * sum;
                if (scale == 0.0 || response > best) {
                    best = response;
                    scale = sigma;
                }
            }
            ASSERT_NEAR(out.at(0, x, y), best, 1e-9) << x << "," << y;
            ASSERT_EQ(out.at(1, x, y), scale) << x << "," << y;
        }
    }
}

TEST(BlobResponse, ReadsPlaneZeroAlone) {
    const auto pixel = [](int32_t plane, int64_t x, int64_t y) {
        return static_cast<double>((x * 5 + y * 3 + plane * 41) % 97);
    };
    const OperationPtr op = makeBlobResponse(1.0, 2.0, 2, BlobPolarity::Bright);
    const ts::Image one = ts::applyDirect(*op, {DataType::Byte}, {0}, 48, 40, pixel);
    const ts::Image three =
        ts::applyDirect(*op, {DataType::Byte, DataType::UInt16, DataType::Float64}, {0, 1, 2}, 48, 40, pixel);
    ASSERT_EQ(one.types, three.types);
    EXPECT_TRUE(one.planes == three.planes);
}

// The framework gives output plane j input plane j's channel, or the last one's when there are fewer.
TEST(BlobResponse, OutputSourceChannels) {
    auto scene = ts::makeSyntheticScene(
        {{32, 32, 0, 0}}, std::vector<slideio::DataType>(3, slideio::DataType::DT_Byte),
        [](int channel, int64_t x, int64_t y) { return static_cast<double>((x + y + channel) % 200); });
    const Configuration config =
        ConfigurationBuilder().tileSize(32, 32).tileSizeFromSlide(false).workerCount(1).build();
    const auto channelsOf = [&](const ChannelSelection& selection) {
        PipelineSpec spec;
        spec.channels(selection).then(makeBlobResponse(1.0, 2.0, 2, BlobPolarity::Bright));
        Pipeline pipeline(scene, config, spec);
        ChannelSink sink;
        pipeline.rasterSink(&sink);
        pipeline.run(nullptr, CancellationToken());
        EXPECT_EQ(sink.tilesWritten(), 1);
        return sink.channels;
    };
    EXPECT_EQ(channelsOf(ChannelSelection().add(2)), (std::vector<int32_t>{2, 2}));
    EXPECT_EQ(channelsOf(ChannelSelection().add(2).add(0)), (std::vector<int32_t>{2, 0}));
}

TEST(BlobResponse, NaNGivesNaNWhereverAScaleSeesIt) {
    constexpr int64_t kCentre = 32;
    const ts::Image out =
        applyTo(makeBlobResponse(1.0, 2.0, 2, BlobPolarity::Bright), 65, [](int64_t x, int64_t y) {
            return x == kCentre && y == kCentre ? std::numeric_limits<double>::quiet_NaN() : 10.0;
        });
    for (int64_t y = 0; y < out.height; ++y) {
        for (int64_t x = 0; x < out.width; ++x) {
            const int64_t d = std::max(std::abs(x - kCentre), std::abs(y - kCentre));
            ASSERT_EQ(std::isnan(out.at(0, x, y)), d <= 6) << x << "," << y;
            if (d <= 6) {
                ASSERT_EQ(out.at(1, x, y), d <= 3 ? 1.0 : 2.0) << x << "," << y;
            }
        }
    }
}

TEST(BlobResponse, TiledEqualsSingleTile) {
    const auto pattern = [](int, int64_t x, int64_t y) {
        return static_cast<double>((x * 7 + y * 13 + (x * y) % 11) % 256) * 3.25 - 100.0;
    };
    auto scene = ts::makeSyntheticScene({{300, 260, 0, 0}}, {slideio::DataType::DT_Float32}, pattern);
    PipelineSpec spec;
    spec.then(makeBlobResponse(1.5, 6.0, 4, BlobPolarity::Bright));
    const ts::Image reference = ts::runEager(scene, spec, 4096, 1);
    ASSERT_EQ(reference.width, 300);
    ASSERT_EQ(reference.height, 260);
    ASSERT_EQ(reference.types, (std::vector<DataType>{DataType::Float32, DataType::Float32}));
    for (int32_t tile : {64, 100, 257}) {
        const ts::Image tiled = ts::runEager(scene, spec, tile, 4);
        ASSERT_EQ(tiled.planes.size(), reference.planes.size());
        EXPECT_TRUE(tiled.planes[0] == reference.planes[0]) << "response, tile " << tile;
        EXPECT_TRUE(tiled.planes[1] == reference.planes[1]) << "scale, tile " << tile;
    }
}
