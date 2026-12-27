// Requirements: UR-PIX-12, UR-ALG-6
//
// FromAuxiliary.WorkingSetIsZero is in test_working_set_pixel.cpp, whose
// executable meters operator new.
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/algorithm/pixel/from_auxiliary.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <core/fake_object_source.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "pixel.from_auxiliary";
// The name runEagerAll() binds its raster under.
constexpr const char* kBinding = "anchors";
constexpr int64_t kWidth = 37;
constexpr int64_t kHeight = 29;
constexpr int32_t kTileSizes[] = {8, 16, 64};

// A level-0 raster held in memory; zero beyond its extent.
class StoredRaster : public TileRasterSource {
public:
    explicit StoredRaster(ts::Image image) : image_(std::move(image)) {}

    void fillTile(BlockView& out) override {
        const Rect64 rect = out.slideRect();
        const int64_t size = dataTypeSizeBytes(planeType());
        for (int32_t p = 0; p < out.planeCount(); ++p) {
            const std::vector<uint8_t>& samples = image_.planes[static_cast<size_t>(p)];
            for (int64_t y = 0; y < out.height(); ++y) {
                auto* row = static_cast<uint8_t*>(out.planeData(p)) + y * out.planeRowStrideBytes(p);
                for (int64_t x = 0; x < out.width(); ++x) {
                    const int64_t atX = rect.x + x;
                    const int64_t atY = rect.y + y;
                    if (atX < 0 || atY < 0 || atX >= image_.width || atY >= image_.height) {
                        std::memset(row + x * size, 0, static_cast<size_t>(size));
                    } else {
                        std::memcpy(row + x * size, &samples[static_cast<size_t>((atY * image_.width + atX) * size)],
                                    static_cast<size_t>(size));
                    }
                }
            }
        }
    }
    DataType planeType() const override { return image_.types.front(); }
    int32_t planeCount() const override { return static_cast<int32_t>(image_.planes.size()); }

private:
    ts::Image image_;
};

// A raster of @p planes planes whose bytes differ by plane, column and row, so
// a swapped plane, a shifted row or a converted sample shows.
ts::Image rasterImage(DataType type, int32_t planes) {
    ts::Image image;
    image.width = kWidth;
    image.height = kHeight;
    const int64_t bytes = kWidth * kHeight * dataTypeSizeBytes(type);
    for (int32_t p = 0; p < planes; ++p) {
        image.types.push_back(type);
        std::vector<uint8_t> samples(static_cast<size_t>(bytes));
        for (int64_t i = 0; i < bytes; ++i) {
            samples[static_cast<size_t>(i)] = static_cast<uint8_t>((i * 31 + i / 251 + p * 97 + 1) % 256);
        }
        image.planes.push_back(std::move(samples));
    }
    return image;
}

std::shared_ptr<ts::SyntheticSource> sceneSource() {
    return std::make_shared<ts::SyntheticSource>(std::vector<ts::SyntheticLevel>{{kWidth, kHeight, 0, 0}},
                                                 std::vector<slideio::DataType>{slideio::DataType::DT_Byte},
                                                 [](int, int64_t, int64_t) { return 200.0; });
}

ts::Image runOver(TileRasterSource& raster, const OperationPtr& op, int32_t tileSize) {
    PipelineSpec spec;
    spec.then(op);
    return ts::runEagerAll(ts::makeSyntheticScene(sceneSource()), spec, tileSize, 4, &raster).raster;
}

// The error of a run with @p raster bound, the tile's own as its
// cause; "" when it succeeds.
std::string runError(TileRasterSource& raster, const OperationPtr& op) {
    try {
        runOver(raster, op, 16);
    } catch (const ProcessorError& e) {
        return e.what();
    }
    return "";
}

OperationParameters bagOf(const char* outputType) {
    OperationParameters p;
    p.setString("auxiliaryName", "x").setString("outputType", outputType);
    return p;
}

// The error of creating the operation by name; "" when it is created.
std::string rejection(const OperationParameters& p) {
    try {
        OperationCatalog::instance().create(kName, p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

void expectContains(const std::string& text, const std::string& part) {
    EXPECT_NE(text.find(part), std::string::npos) << "\"" << text << "\" lacks \"" << part << "\"";
}

} // namespace

TEST(FromAuxiliary, CopiesAllPlanesOfAStoredRaster) {
    for (int32_t t = 0; t < static_cast<int32_t>(DataType::Unknown); ++t) {
        const auto type = static_cast<DataType>(t);
        const ts::Image image = rasterImage(type, 3);
        StoredRaster raster(image);
        for (const int32_t tileSize : kTileSizes) {
            SCOPED_TRACE(std::string(dataTypeName(type)) + ", tile " + std::to_string(tileSize));
            const ts::Image out = runOver(raster, makeFromAuxiliary(kBinding, type, -1, 3), tileSize);
            EXPECT_EQ(out.types, image.types);
            EXPECT_TRUE(out.planes == image.planes);
        }
    }

    // As the chain's first operation it reads no pixel of the scene, and a
    // later operation's halo is served from the raster.
    const ts::Image image = rasterImage(DataType::Byte, 1);
    StoredRaster raster(image);
    const auto source = sceneSource();
    PipelineSpec blurred;
    blurred.then(makeFromAuxiliary(kBinding, DataType::Byte)).then(makeGaussianBlur(1.0, 5));
    const ts::Image whole = ts::runEagerAll(ts::makeSyntheticScene(source), blurred, 64, 1, &raster).raster;
    const ts::Image tiled = ts::runEagerAll(ts::makeSyntheticScene(source), blurred, 8, 4, &raster).raster;
    EXPECT_EQ(source->readCount(), 0);
    EXPECT_TRUE(whole.planes == tiled.planes);
    // Pixels beyond the level read as zero in the raster as in a scene.
    const auto sceneOfRaster = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [&image](int, int64_t x, int64_t y) { return image.at(0, x, y); });
    PipelineSpec blurOnly;
    blurOnly.then(makeGaussianBlur(1.0, 5));
    EXPECT_TRUE(whole.planes == ts::runEager(sceneOfRaster, blurOnly, 64, 1).planes);
}

TEST(FromAuxiliary, CopiesOnePlane) {
    const ts::Image image = rasterImage(DataType::UInt16, 3);
    StoredRaster raster(image);
    for (int32_t plane = 0; plane < 3; ++plane) {
        for (const int32_t tileSize : kTileSizes) {
            SCOPED_TRACE("plane " + std::to_string(plane) + ", tile " + std::to_string(tileSize));
            const ts::Image out = runOver(raster, makeFromAuxiliary(kBinding, DataType::UInt16, plane), tileSize);
            ASSERT_EQ(out.types, std::vector<DataType>{DataType::UInt16});
            EXPECT_TRUE(out.planes.front() == image.planes[static_cast<size_t>(plane)]);
        }
    }
}

TEST(FromAuxiliary, CopiesARasterisedLayer) {
    // Two labelled squares, the first across the seams of the 8-pixel tiles,
    // and one of another layer.
    FakeObjectSource objects({rec(1, 5, 6, 7, 42), rec(1, 20, 3, 4, 9), rec(2, 30, 20, 5, 13)});
    const TileRasterSourcePtr layer = makeLayerRasterSource(objects, LayerId(1), LayerRasterContent::Label);
    std::vector<int32_t> expected(static_cast<size_t>(kWidth * kHeight), 0);
    const auto fill = [&expected](int64_t left, int64_t top, int64_t side, int32_t label) {
        for (int64_t y = top; y < top + side; ++y) {
            for (int64_t x = left; x < left + side; ++x) {
                expected[static_cast<size_t>(y * kWidth + x)] = label;
            }
        }
    };
    fill(5, 6, 7, 42);
    fill(20, 3, 4, 9);
    // One worker: the fake source records its last query without a lock.
    for (const int32_t tileSize : kTileSizes) {
        SCOPED_TRACE(tileSize);
        PipelineSpec spec;
        spec.then(makeFromAuxiliary(kBinding, DataType::Int32));
        const ts::Image out =
            ts::runEagerAll(ts::makeSyntheticScene(sceneSource()), spec, tileSize, 1, layer.get()).raster;
        ASSERT_EQ(out.types, std::vector<DataType>{DataType::Int32});
        std::vector<int32_t> samples(expected.size());
        ASSERT_EQ(out.planes.front().size(), samples.size() * sizeof(int32_t));
        std::memcpy(samples.data(), out.planes.front().data(), out.planes.front().size());
        EXPECT_EQ(samples, expected);
    }
}

TEST(FromAuxiliary, RefusalsNameTheBinding) {
    StoredRaster raster(rasterImage(DataType::UInt16, 3));

    // Bound under another name than the operation reads.
    expectContains(runError(raster, makeFromAuxiliary("other", DataType::UInt16, -1, 3)),
                   "pixel.from_auxiliary: binding 'other' is not bound");
    expectContains(runError(raster, makeFromAuxiliary(kBinding, DataType::Float32, -1, 3)),
                   "pixel.from_auxiliary: binding 'anchors' has type UInt16, the operation declares Float32");
    for (const int32_t planeCount : {1, 2, 4}) {
        expectContains(runError(raster, makeFromAuxiliary(kBinding, DataType::UInt16, -1, planeCount)),
                       "pixel.from_auxiliary: binding 'anchors' has 3 planes, parameter 'planeCount' is " +
                           std::to_string(planeCount));
    }
    expectContains(runError(raster, makeFromAuxiliary(kBinding, DataType::UInt16, 3)),
                   "pixel.from_auxiliary: binding 'anchors' has 3 planes, parameter 'plane' is 3");
    EXPECT_EQ(runError(raster, makeFromAuxiliary(kBinding, DataType::UInt16, 2)), "");
}

TEST(FromAuxiliary, ParametersAreValidatedAtCreation) {
    // The defaults fill the bag, and the factory function makes the same operation.
    const OperationPtr byName = OperationCatalog::instance().create(kName, bagOf("Int16"));
    EXPECT_EQ(byName->parameters().count(), 4);
    EXPECT_STREQ(byName->parameters().getString("auxiliaryName", nullptr), "x");
    int64_t plane = 7;
    int64_t planeCount = 7;
    EXPECT_TRUE(byName->parameters().getInt("plane", plane));
    EXPECT_TRUE(byName->parameters().getInt("planeCount", planeCount));
    EXPECT_EQ(plane, -1);
    EXPECT_EQ(planeCount, 1);
    EXPECT_STREQ(byName->parameters().getString("outputType", nullptr), "Int16");
    EXPECT_TRUE(detail::parametersEqual(byName->parameters(), makeFromAuxiliary("x", DataType::Int16)->parameters()));

    // What the run needs is known at creation, whatever the input.
    EXPECT_EQ(byName->arity(), ChannelArity::Joint);
    EXPECT_FALSE(byName->requiresUniformTypes());
    EXPECT_FALSE(byName->readsSceneInput());
    EXPECT_EQ(byName->outputType(DataType::Byte), DataType::Int16);
    EXPECT_EQ(makeFromAuxiliary("x", DataType::Int16, -1, 5)->outputPlaneCount(2), 5);
    EXPECT_EQ(makeFromAuxiliary("x", DataType::Int16, 4)->outputPlaneCount(2), 1);

    // planeCount beside a plane: 1 or absent only, the refusal naming both.
    EXPECT_EQ(rejection(bagOf("Byte").setInt("plane", 2)), "");
    EXPECT_EQ(rejection(bagOf("Byte").setInt("plane", 2).setInt("planeCount", 1)), "");
    const std::string both = rejection(bagOf("Byte").setInt("plane", 0).setInt("planeCount", 3));
    expectContains(both, "'planeCount'");
    expectContains(both, "'plane'");

    // Required keys.
    OperationParameters noType;
    noType.setString("auxiliaryName", "x");
    expectContains(rejection(noType), "pixel.from_auxiliary: parameter 'outputType' is required");
    OperationParameters noName;
    noName.setString("outputType", "Byte");
    expectContains(rejection(noName), "pixel.from_auxiliary: parameter 'auxiliaryName'");
    expectContains(rejection(bagOf("Byte").setString("auxiliaryName", "")), "'auxiliaryName'");

    // Values out of range, those beyond 32 bits included, and unknown spellings and keys.
    const int64_t beyond = int64_t{std::numeric_limits<int32_t>::max()} + 1;
    expectContains(rejection(bagOf("Byte").setInt("plane", -2)), "'plane'");
    expectContains(rejection(bagOf("Byte").setInt("plane", beyond)), "'plane'");
    expectContains(rejection(bagOf("Byte").setInt("planeCount", 0)), "'planeCount'");
    expectContains(rejection(bagOf("Byte").setInt("planeCount", beyond)), "is above 4096");
    EXPECT_EQ(rejection(bagOf("Byte").setInt("planeCount", 4096)), "");
    expectContains(rejection(bagOf("Byte").setInt("planeCount", 5000)),
                   "pixel.from_auxiliary: planeCount 5000 is above 4096");
    const std::string spelling = rejection(bagOf("Float31"));
    expectContains(spelling, "'outputType'");
    EXPECT_EQ(spelling.find("Float31"), std::string::npos) << spelling;
    expectContains(rejection(bagOf("Unknown")), "'outputType'");
    expectContains(rejection(bagOf("Byte").setInt("planes", 1)), "planes");

    EXPECT_THROW(makeFromAuxiliary(nullptr, DataType::Byte), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("", DataType::Byte), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("x", DataType::Unknown), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("x", DataType::Byte, -2), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("x", DataType::Byte, -1, 0), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("x", DataType::Byte, -1, 4097), InvalidArgumentError);
    EXPECT_THROW(makeFromAuxiliary("x", DataType::Byte, 0, 2), InvalidArgumentError);
}
