// Requirements: UR-SEG-11
#include <slideio/processor/algorithm/registry.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/block_chain.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <pipeline/test_support/executor_support.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>
#include <pipeline/test_support/test_operations.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

// The source every apply() of "test.block_chain_cancel" cancels.
CancellationSource* gCancelSource = nullptr;

// "test.block_chain_cancel": PerChannel, Byte, halo 0; copies its input and cancels
// gCancelSource, so the step after it must not run.
class CancellingOperation : public Operation {
public:
    explicit CancellingOperation(const OperationParameters& parameters) : parameters_(parameters) {}
    const char* name() const override { return "test.block_chain_cancel"; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        for (int64_t y = 0; y < out.height(); ++y) {
            std::memcpy(static_cast<uint8_t*>(out.planeData(0)) + y * out.planeRowStrideBytes(0),
                        static_cast<const uint8_t*>(in.planeData(0)) + y * in.planeRowStrideBytes(0),
                        static_cast<size_t>(out.width()));
        }
        if (gCancelSource != nullptr) {
            gCancelSource->cancel();
        }
    }

private:
    OperationParameters parameters_;
};

OperationPtr makeCancelling(const OperationParameters& parameters) {
    return std::make_shared<CancellingOperation>(parameters);
}

void registerOperations() {
    registerBuiltinOperations();
    ts::registerProbeOperation();
    if (!OperationCatalog::instance().isRegistered("test.block_chain_cancel")) {
        OperationCatalog::instance().registerFactory(
            std::make_shared<ts::PrototypeFactory>(&makeCancelling, "test only", "O(pixels)"));
    }
}

// One tightly packed plane per type, width x height, as a block at level 0.
struct Block {
    int64_t width;
    int64_t height;
    std::vector<DataType> types;
    std::vector<std::vector<uint8_t>> planes;

    Block(int64_t w, int64_t h, std::vector<DataType> planeTypes) : width(w), height(h), types(std::move(planeTypes)) {
        for (DataType type : types) {
            planes.emplace_back(static_cast<size_t>(w * h * dataTypeSizeBytes(type)), uint8_t{0});
        }
    }

    BlockView view() {
        std::vector<BlockPlane> p;
        for (size_t i = 0; i < planes.size(); ++i) {
            p.push_back(BlockPlane{planes[i].data(), types[i], width * dataTypeSizeBytes(types[i]),
                                   static_cast<int32_t>(i)});
        }
        return BlockView(width, height, Rect64{0, 0, width, height}, 0, p.data(), static_cast<int32_t>(p.size()));
    }

    template <typename T>
    T& at(size_t plane, int64_t x, int64_t y) {
        return reinterpret_cast<T*>(planes[plane].data())[y * width + x];
    }
};

BlockInputs inputsOf(const BlockView& view) {
    BlockInputs in;
    in.input = &view;
    in.sourceInput = &view;
    in.rectAtLevel = Rect64{0, 0, view.width(), view.height()};
    in.level = 0;
    in.levelScale = 1.0;
    return in;
}

OperationParameters doubleParameter(const char* key, double value) {
    OperationParameters p;
    p.setDouble(key, value);
    return p;
}

OperationParameters intParameter(const char* key, int64_t value) {
    OperationParameters p;
    p.setInt(key, value);
    return p;
}

// The chain's JSON, through the length query and a buffer of that size.
std::string jsonOf(const BlockChain& chain) {
    const int32_t length = chain.toJson(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    EXPECT_EQ(chain.toJson(&text[0], length + 1), length);
    text.resize(static_cast<size_t>(length));
    return text;
}

// What validate() throws, or "" when it passes.
std::string refusal(const BlockChain& chain, DataType type, int32_t planes) {
    try {
        chain.validate(type, planes);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return std::string();
}

// A raster sink that keeps the one tile a single-tile run writes.
class OneTileSink : public RasterSink {
public:
    void writeTile(const BlockView& tile) override {
        ++tiles_;
        width_ = tile.width();
        height_ = tile.height();
        bytes_.clear();
        const int64_t size = dataTypeSizeBytes(tile.planeType(0));
        for (int64_t y = 0; y < tile.height(); ++y) {
            const auto* row = static_cast<const uint8_t*>(tile.planeData(0)) + y * tile.planeRowStrideBytes(0);
            bytes_.insert(bytes_.end(), row, row + tile.width() * size);
        }
    }
    void flush() override {}
    int64_t tilesWritten() const override { return tiles_; }

    int64_t tiles_ = 0;
    int64_t width_ = 0;
    int64_t height_ = 0;
    std::vector<uint8_t> bytes_;
};

} // namespace

TEST(BlockChain, FromJsonAndToJsonRoundTrip) {
    registerOperations();
    // The bag keeps its keys sorted, so this is the canonical spelling toJson() writes.
    const std::string json =
        "[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{\"sigma\":1.5}},"
        "{\"name\":\"segment.connected_components\",\"parameters\":{\"connectivity\":\"FourConnected\","
        "\"minimumAreaPx\":10}}]";
    const BlockChain chain = BlockChain::fromJson(json.c_str());
    EXPECT_EQ(chain.size(), 2);
    EXPECT_FALSE(chain.empty());
    EXPECT_TRUE(chain.producesObjects());
    EXPECT_EQ(jsonOf(chain), json);
    EXPECT_EQ(jsonOf(BlockChain::fromJson(jsonOf(chain).c_str())), json);
    // A shorter buffer receives a truncated, terminated text; the length is the whole text's.
    char shortBuffer[5] = {'x', 'x', 'x', 'x', 'x'};
    EXPECT_EQ(chain.toJson(shortBuffer, 5), static_cast<int32_t>(json.size()));
    EXPECT_STREQ(shortBuffer, json.substr(0, 4).c_str());

    // The same chain built step by step writes the same JSON.
    BlockChain built;
    EXPECT_TRUE(built.empty());
    EXPECT_EQ(jsonOf(built), "[]");
    OperationParameters components;
    components.setInt("minimumAreaPx", 10);
    components.setString("connectivity", "FourConnected");
    built.add("pixel.gaussian_blur", doubleParameter("sigma", 1.5)).add("segment.connected_components", components);
    EXPECT_EQ(jsonOf(built), json);

    // Copies share the steps; a moved-from chain is empty.
    BlockChain copy(built);
    EXPECT_EQ(jsonOf(copy), json);
    BlockChain moved(std::move(copy));
    EXPECT_EQ(moved.size(), 2);
    EXPECT_TRUE(copy.empty());  // NOLINT(bugprone-use-after-move)

    // The halo is the sum of the steps', the outputs follow the chain.
    const Halo blur = OperationCatalog::instance().create("pixel.gaussian_blur", doubleParameter("sigma", 1.5))->halo();
    const Halo halo = chain.halo();
    EXPECT_EQ(halo.left, blur.left);
    EXPECT_EQ(halo.bottom, blur.bottom);
    EXPECT_EQ(chain.outputType(DataType::Byte, 1), DataType::Int32);
    EXPECT_EQ(chain.outputPlaneCount(1), 1);
    EXPECT_EQ(BlockChain().outputType(DataType::UInt16, 1), DataType::UInt16);
    EXPECT_THROW(BlockChain().outputType(DataType::UInt16, 0), InvalidArgumentError);
    EXPECT_EQ(BlockChain().outputPlaneCount(3), 3);
    EXPECT_TRUE(BlockChain().halo().isEmpty());

    // Refusals name the element.
    const auto fromJsonRefusal = [](const char* text) {
        try {
            BlockChain::fromJson(text);
        } catch (const InvalidArgumentError& e) {
            return std::string(e.what());
        }
        return std::string();
    };
    EXPECT_EQ(fromJsonRefusal("[]"), "BlockChain: a chain needs at least one step");
    EXPECT_NE(fromJsonRefusal(nullptr).find("BlockChain: "), std::string::npos);
    EXPECT_NE(fromJsonRefusal("{\"name\":\"x\"}").find("BlockChain: "), std::string::npos);
    EXPECT_NE(fromJsonRefusal("[{\"name\":").find("BlockChain: "), std::string::npos);
    const std::string unknown =
        fromJsonRefusal("[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{}},{\"name\":\"no.such\",\"parameters\":{}}]");
    EXPECT_NE(unknown.find("BlockChain: operations[1]"), std::string::npos) << unknown;
    const std::string noParameters = fromJsonRefusal("[{\"name\":\"pixel.gaussian_blur\"}]");
    EXPECT_NE(noParameters.find("BlockChain: operations[0]"), std::string::npos) << noParameters;
    const std::string badName = fromJsonRefusal("[{\"name\":5,\"parameters\":{}}]");
    EXPECT_NE(badName.find("BlockChain: operations[0]"), std::string::npos) << badName;
    const std::string repeated =
        fromJsonRefusal("[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{\"sigma\":1,\"sigma\":2}}]");
    EXPECT_NE(repeated.find("BlockChain: operations[0]"), std::string::npos) << repeated;
    const std::string badParameter =
        fromJsonRefusal("[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{\"nonsense\":1}}]");
    EXPECT_NE(badParameter.find("BlockChain: operations[0]"), std::string::npos) << badParameter;
}

TEST(BlockChain, ValidationRefusals) {
    registerOperations();
    const OperationParameters none;

    BlockChain good;
    good.add("pixel.gaussian_blur", doubleParameter("sigma", 1.5))
        .add("pixel.threshold_fixed", doubleParameter("value", 100.0))
        .add("segment.connected_components", none);
    EXPECT_EQ(refusal(good, DataType::Byte, 1), "");
    EXPECT_EQ(refusal(BlockChain(), DataType::Byte, 1), "");

    BlockChain otsu;
    otsu.add("pixel.threshold_otsu", none).add("segment.connected_components", none);
    const std::string global = refusal(otsu, DataType::Byte, 1);
    EXPECT_NE(global.find("BlockChain: step 0 (pixel.threshold_otsu)"), std::string::npos) << global;
    EXPECT_NE(global.find("global context"), std::string::npos) << global;

    BlockChain early;
    early.add("segment.connected_components", none).add("pixel.threshold_fixed", none);
    const std::string notLast = refusal(early, DataType::Byte, 1);
    EXPECT_NE(notLast.find("BlockChain: step 0 (segment.connected_components)"), std::string::npos) << notLast;
    EXPECT_NE(notLast.find("last"), std::string::npos) << notLast;

    BlockChain contours;
    contours.add("pixel.threshold_fixed", none).add("segment.contours", none);
    const std::string notLabels = refusal(contours, DataType::Byte, 1);
    EXPECT_NE(notLabels.find("BlockChain: step 1 (segment.contours)"), std::string::npos) << notLabels;
    EXPECT_NE(notLabels.find("label plane"), std::string::npos) << notLabels;

    BlockChain colour;
    colour.add("pixel.colour_convert", none).add("segment.connected_components", none);
    const std::string type = refusal(colour, DataType::Int32, 3);
    EXPECT_NE(type.find("BlockChain: step 0 (pixel.colour_convert)"), std::string::npos) << type;
    EXPECT_NE(type.find(dataTypeName(DataType::Int32)), std::string::npos) << type;
    EXPECT_EQ(refusal(colour, DataType::Byte, 3), "");

    BlockChain pixels;
    pixels.add("pixel.gaussian_blur", doubleParameter("sigma", 1.5))
        .add("pixel.threshold_fixed", doubleParameter("value", 100.0));
    const std::string noSegmenter = refusal(pixels, DataType::Byte, 1);
    EXPECT_NE(noSegmenter.find("BlockChain: step 1 (pixel.threshold_fixed)"), std::string::npos) << noSegmenter;
    EXPECT_NE(noSegmenter.find("must end"), std::string::npos) << noSegmenter;

    EXPECT_NE(refusal(good, DataType::Byte, 0).find("BlockChain: "), std::string::npos);
}

// A Joint first step that takes three planes: the chain's output type is asked
// for the plane count validate() passed, not for one plane.
TEST(BlockChain, OutputTypeFollowsThePlaneCount) {
    registerOperations();
    ts::registerTestOperations();
    BlockChain chain;
    chain.add("test.threePlanes", OperationParameters()).add("segment.connected_components", OperationParameters());
    ASSERT_EQ(refusal(chain, DataType::Byte, 3), "");
    EXPECT_EQ(chain.outputType(DataType::Byte, 3), DataType::Int32);
    EXPECT_EQ(chain.outputPlaneCount(3), 1);
    EXPECT_THROW(chain.outputType(DataType::Byte, 1), InvalidArgumentError);
    EXPECT_EQ(BlockChain().outputType(DataType::UInt16, 3), DataType::UInt16);
}

// What a chain is made of is refused before what it is fed: a chain that does
// not end in a segmenter says so for every input, plane count aside.
TEST(BlockChain, StructureIsRefusedBeforeTypes) {
    registerOperations();
    ts::registerTestOperations();
    BlockChain chain;
    chain.add("test.threePlanes", OperationParameters()).add("pixel.threshold_fixed", doubleParameter("value", 100.0));
    const std::string onePlane = refusal(chain, DataType::Byte, 1);
    EXPECT_NE(onePlane.find("BlockChain: step 1 (pixel.threshold_fixed)"), std::string::npos) << onePlane;
    EXPECT_NE(onePlane.find("must end"), std::string::npos) << onePlane;
    EXPECT_EQ(onePlane, refusal(chain, DataType::Byte, 3));
}

TEST(BlockChain, WorkingSetFollowsTheSteps) {
    registerOperations();
    BlockChain chain;
    chain.add("pixel.threshold_fixed", doubleParameter("value", 100.0))
        .add("segment.connected_components", OperationParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    const int64_t threshold = catalog.workingSetBytesPerLevelPixel("pixel.threshold_fixed");
    const int64_t components = catalog.workingSetBytesPerLevelPixel("segment.connected_components");
    // Two UInt16 planes: the source copy (4), then threshold_fixed reading the copy
    // and writing two Byte planes (2), then connected_components reading them and
    // writing one Int32 plane (2 + 4).
    const int64_t expected = 4 + std::max(threshold + 2, components + 2 + 4);
    EXPECT_EQ(chain.workingSetBytesPerPixel(DataType::UInt16, 2), expected);
    EXPECT_EQ(BlockChain().workingSetBytesPerPixel(DataType::UInt16, 2), 0);

    // The per-call figure is the largest step's, here segment.connected_components' 16384.
    const OperationPtr thresholdOp = catalog.create("pixel.threshold_fixed", doubleParameter("value", 100.0));
    const OperationPtr componentsOp = catalog.create("segment.connected_components", OperationParameters());
    ASSERT_GT(componentsOp->workingSetBytesPerTile(), thresholdOp->workingSetBytesPerTile());
    EXPECT_EQ(chain.workingSetBytesPerCall(), componentsOp->workingSetBytesPerTile());
    EXPECT_EQ(chain.workingSetBytesPerCall(), 16384);
    BlockChain blur;
    blur.add("pixel.gaussian_blur", doubleParameter("sigma", 1.5));
    const int64_t blurPerCall =
        catalog.create("pixel.gaussian_blur", doubleParameter("sigma", 1.5))->workingSetBytesPerTile();
    ASSERT_GT(blurPerCall, 0);
    EXPECT_EQ(blur.workingSetBytesPerCall(), blurPerCall);
    EXPECT_EQ(BlockChain().workingSetBytesPerCall(), 0);
}

TEST(BlockChain, PixelChainEqualsOneTilePipeline) {
    registerOperations();
    constexpr int64_t kSize = 40;
    const auto pixel = [](int64_t x, int64_t y) { return static_cast<double>((x * 37 + y * 91 + x * y) % 256); };
    const std::string operations =
        "[{\"name\":\"pixel.gaussian_blur\",\"parameters\":{\"sigma\":2.0}},"
        "{\"name\":\"pixel.threshold_fixed\",\"parameters\":{\"value\":120.0}}]";

    // The pipeline: one tile of 4096 over a 40 x 40 level.
    PipelineSpec spec = PipelineSpec::fromJson(
        ("{\"specVersion\":1,\"channels\":\"all\",\"analysisLevel\":0,\"operations\":" + operations + "}").c_str());
    auto scene = ts::makeSyntheticScene({{kSize, kSize, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [&](int, int64_t x, int64_t y) { return pixel(x, y); });
    const Configuration config =
        ConfigurationBuilder().tileSize(4096, 4096).tileSizeFromSlide(false).workerCount(1).build();
    Pipeline pipeline(scene, config, spec);
    OneTileSink sink;
    pipeline.rasterSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    ASSERT_EQ(sink.tiles_, 1);
    ASSERT_EQ(sink.width_, kSize);
    ASSERT_EQ(sink.height_, kSize);

    // The chain on the same block.
    const BlockChain chain = BlockChain::fromJson(operations.c_str());
    Block input(kSize, kSize, {DataType::Byte});
    for (int64_t y = 0; y < kSize; ++y) {
        for (int64_t x = 0; x < kSize; ++x) {
            input.at<uint8_t>(0, x, y) = static_cast<uint8_t>(pixel(x, y));
        }
    }
    ASSERT_EQ(chain.outputType(DataType::Byte, 1), DataType::Byte);
    Block output(kSize, kSize, {DataType::Byte});
    const BlockView inputView = input.view();
    BlockView outputView = output.view();
    chain.evaluate(inputsOf(inputView), outputView, CancellationToken());
    EXPECT_EQ(output.planes[0], sink.bytes_);
    // Not trivially equal: both values occur.
    const std::set<uint8_t> values(output.planes[0].begin(), output.planes[0].end());
    EXPECT_EQ(values.size(), 2u);
}

TEST(BlockChain, SegmenterWritesLabelsForEveryRegionIncludingEdgeTouching) {
    registerOperations();
    constexpr int64_t kSize = 30;
    Block input(kSize, kSize, {DataType::Byte});
    // A 5 x 6 region touching the left edge, and a 2 x 2 one below minimumAreaPx.
    for (int64_t y = 5; y < 11; ++y) {
        for (int64_t x = 0; x < 5; ++x) {
            input.at<uint8_t>(0, x, y) = 200;
        }
    }
    for (int64_t y = 20; y < 22; ++y) {
        for (int64_t x = 20; x < 22; ++x) {
            input.at<uint8_t>(0, x, y) = 200;
        }
    }
    BlockChain chain;
    chain.add("segment.connected_components", intParameter("minimumAreaPx", 10));
    chain.validate(DataType::Byte, 1);
    Block output(kSize, kSize, {DataType::Int32});
    const BlockView inputView = input.view();
    BlockView outputView = output.view();
    chain.evaluate(inputsOf(inputView), outputView, CancellationToken());
    for (int64_t y = 0; y < kSize; ++y) {
        for (int64_t x = 0; x < kSize; ++x) {
            const bool edge = y >= 5 && y < 11 && x < 5;
            const bool small = y >= 20 && y < 22 && x >= 20 && x < 22;
            EXPECT_EQ(output.at<int32_t>(0, x, y), edge ? 1 : small ? 2 : 0) << x << ", " << y;
        }
    }
}

TEST(BlockChain, WatershedOnABlockLabelsTwoBasins) {
    registerOperations();
    // Two cones of radius 10 whose peaks lie 16 apart; their union is the foreground.
    constexpr int64_t kWidth = 64;
    constexpr int64_t kHeight = 48;
    Block input(kWidth, kHeight, {DataType::Float32});
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const double a = 10.0 - std::hypot(static_cast<double>(x - 24), static_cast<double>(y - 24));
            const double b = 10.0 - std::hypot(static_cast<double>(x - 40), static_cast<double>(y - 24));
            input.at<float>(0, x, y) = static_cast<float>(std::max(0.0, std::max(a, b)));
        }
    }
    BlockChain chain;
    chain.add("segment.watershed", OperationParameters());
    chain.validate(DataType::Float32, 1);
    EXPECT_GT(chain.halo().left, 0);
    Block output(kWidth, kHeight, {DataType::Int32});
    const BlockView inputView = input.view();
    BlockView outputView = output.view();
    chain.evaluate(inputsOf(inputView), outputView, CancellationToken());
    EXPECT_EQ(output.at<int32_t>(0, 24, 24), 1);
    EXPECT_EQ(output.at<int32_t>(0, 40, 24), 2);
    EXPECT_EQ(output.at<int32_t>(0, 0, 0), 0);
    std::set<int32_t> labels;
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const int32_t label = output.at<int32_t>(0, x, y);
            labels.insert(label);
            EXPECT_EQ(label != 0, input.at<float>(0, x, y) > 0.0f) << x << ", " << y;
        }
    }
    EXPECT_EQ(labels, (std::set<int32_t>{0, 1, 2}));
}

TEST(BlockChain, CancellationBetweenOperations) {
    registerOperations();
    BlockChain chain;
    chain.add("test.block_chain_cancel", OperationParameters()).add("test.probe", intParameter("copy", 1));
    Block input(8, 8, {DataType::Byte});
    Block output(8, 8, {DataType::Float32});
    const BlockView inputView = input.view();
    BlockView outputView = output.view();
    CancellationSource source;
    gCancelSource = &source;
    ts::ProbeOperation::resetCounters();
    EXPECT_THROW(chain.evaluate(inputsOf(inputView), outputView, source.token()), CancelledError);
    gCancelSource = nullptr;
    EXPECT_EQ(ts::ProbeOperation::applyCount(), 0);
    EXPECT_TRUE(source.token().isCancelled());

    // Not cancelled, both steps run.
    chain.evaluate(inputsOf(inputView), outputView, CancellationToken());
    EXPECT_EQ(ts::ProbeOperation::applyCount(), 1);
}

TEST(BlockChain, EmptyChainEvaluatesToNothing) {
    registerOperations();
    Block input(6, 4, {DataType::Byte});
    Block output(6, 4, {DataType::Byte});
    for (uint8_t& v : output.planes[0]) {
        v = 7;
    }
    const BlockView inputView = input.view();
    BlockView outputView = output.view();
    BlockChain().evaluate(inputsOf(inputView), outputView, CancellationToken());
    for (uint8_t v : output.planes[0]) {
        EXPECT_EQ(v, 7);
    }
}

TEST(BlockChain, EvaluateRefusesAMismatchedOutput) {
    registerOperations();
    BlockChain chain;
    chain.add("segment.connected_components", OperationParameters());
    Block input(6, 4, {DataType::Byte});
    const BlockView inputView = input.view();
    Block wrongType(6, 4, {DataType::Byte});
    BlockView wrongTypeView = wrongType.view();
    try {
        chain.evaluate(inputsOf(inputView), wrongTypeView, CancellationToken());
        ADD_FAILURE() << "a Byte output was accepted";
    } catch (const InvalidArgumentError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find("6 x 4 with 1 planes (Int32)"), std::string::npos) << message;
        EXPECT_NE(message.find(dataTypeName(DataType::Byte)), std::string::npos) << message;
    }
    Block wrongSize(5, 4, {DataType::Int32});
    BlockView wrongSizeView = wrongSize.view();
    try {
        chain.evaluate(inputsOf(inputView), wrongSizeView, CancellationToken());
        ADD_FAILURE() << "a 5 x 4 output was accepted";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("not 5 x 4"), std::string::npos) << e.what();
    }
    BlockInputs wrongBlock = inputsOf(inputView);
    wrongBlock.rectAtLevel = Rect64{0, 0, 7, 4};
    try {
        chain.evaluate(wrongBlock, wrongSizeView, CancellationToken());
        ADD_FAILURE() << "an input smaller than the block was accepted";
    } catch (const InvalidArgumentError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find("the block is 7 x 4 but the input is 6 x 4"), std::string::npos) << message;
    }
    BlockInputs noInput = inputsOf(inputView);
    noInput.input = nullptr;
    Block right(6, 4, {DataType::Int32});
    BlockView rightView = right.view();
    EXPECT_THROW(chain.evaluate(noInput, rightView, CancellationToken()), InvalidArgumentError);
}
