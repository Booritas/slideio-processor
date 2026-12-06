// Requirements: UR-EXE-2, UR-EXT-4
#include <slideio/processor/algorithm/registry.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>

#include <pipeline/detail/pipeline_impl.hpp>
#include <pipeline/detail/run_plan.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>
#include <pipeline/test_support/test_operations.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kProbeName = "test.levelState";

// "test.levelState": Joint, global context, halo 2, Byte. Its state is 1000 bytes
// plus one byte per level pixel accumulated, or int64's maximum beyond the 1000 with
// "saturate" set; accumulate, combine, finalise and apply do nothing.
class LevelStateOperation : public Operation {
public:
    explicit LevelStateOperation(const OperationParameters& parameters) : parameters_(parameters) {}
    const char* name() const override { return kProbeName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::uniform(2); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}
    bool needsGlobalContext() const override { return true; }
    void accumulate(const OperationContext&) override {}
    void combine(const Operation&) override {}
    void finalizeAccumulation() override {}
    int64_t accumulatedStateBytes(int32_t) const override { return 1000; }
    int64_t accumulatedStateBytesOver(int64_t levelPixels, int32_t) const override {
        int64_t saturate = 0;
        return parameters_.getInt("saturate", saturate) && saturate != 0 ? std::numeric_limits<int64_t>::max()
                                                                         : levelPixels;
    }

private:
    OperationParameters parameters_;
};

// An operation that declares nothing beyond the required members.
class PlainOperation : public Operation {
public:
    const char* name() const override { return "test.plainState"; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}

private:
    OperationParameters parameters_;
};

void registerProbe() {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered(kProbeName)) {
        catalog.registerFactory(std::make_shared<ts::PrototypeFactory>(
            [](const OperationParameters& p) -> OperationPtr { return std::make_shared<LevelStateOperation>(p); },
            "Definition: a probe whose state grows by one byte per level pixel", "O(1)"));
    }
}

double flat(int, int64_t, int64_t) { return 0.0; }

// A one-level 100 x 60 Byte scene through the probe, tiled 32 x 32: a 4 x 2 grid.
Pipeline probePipeline(const OperationParameters& parameters = OperationParameters()) {
    registerProbe();
    auto scene = ts::makeSyntheticScene(std::vector<ts::SyntheticLevel>{{100, 60, 0, 0}},
                                        std::vector<slideio::DataType>{slideio::DataType::DT_Byte}, flat);
    PipelineSpec spec;
    spec.operation(kProbeName, parameters);
    const Configuration config = ConfigurationBuilder().tileSize(32, 32).tileSizeFromSlide(false).workerCount(2).build();
    return Pipeline(scene, config, spec);
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

} // namespace

TEST(AccumulatedStateOver, PlanChargesTheRunInstanceOverTheHaloedTiles) {
    Pipeline pipeline = probePipeline();
    pipeline.validate();
    const detail::RunPlan& plan = detail::PipelineAccess::plan(pipeline);
    ASSERT_EQ(plan.grid.tileCount(), 8);
    // The grid's tiles are 32, 32, 32 and 4 wide, 32 and 28 high; each grows by 2 on every side.
    int64_t haloedPixels = 0;
    for (int64_t w : {32, 32, 32, 4}) {
        for (int64_t h : {32, 28}) {
            haloedPixels += (w + 4) * (h + 4);
        }
    }
    int64_t fromGrid = 0;
    for (int64_t i = 0; i < plan.grid.tileCount(); ++i) {
        const Rect64 tile = plan.grid.tileRectAtLevel(i);
        fromGrid += (tile.width + 4) * (tile.height + 4);
    }
    ASSERT_EQ(fromGrid, haloedPixels);
    ASSERT_EQ(plan.runInstanceStateBytes.size(), 1u);
    ASSERT_EQ(plan.accumulatedStateBytes.size(), 1u);
    EXPECT_EQ(plan.runInstanceStateBytes[0], 1000 + haloedPixels);
    EXPECT_EQ(plan.accumulatedStateBytes[0], 1000 + 36 * 36);
}

TEST(AccumulatedStateOver, ValidateRefusesAStateAboveTheCeiling) {
    int64_t need = 0;
    {
        Pipeline generous = probePipeline();
        generous.memoryBudget(makeMemoryBudget(int64_t(1) << 40));
        generous.validate();
        const detail::RunPlan& plan = detail::PipelineAccess::plan(generous);
        need = plan.tileBytes + plan.runInstanceStateBytes[0] + plan.accumulatedStateBytes[0];
    }
    Pipeline refused = probePipeline();
    refused.memoryBudget(makeMemoryBudget(need - 1));
    try {
        refused.validate();
        FAIL() << "validate() accepted a ceiling one byte below the need";
    } catch (const InvalidArgumentError& e) {
        EXPECT_TRUE(contains(e.what(), kProbeName)) << e.what();
        EXPECT_TRUE(contains(e.what(), "accumulated state")) << e.what();
    }
    Pipeline fits = probePipeline();
    fits.memoryBudget(makeMemoryBudget(need));
    EXPECT_NO_THROW(fits.validate());
}

TEST(AccumulatedStateOver, ValidateRefusesASaturatedStateUnderTheLargestCeiling) {
    OperationParameters parameters;
    parameters.setInt("saturate", 1);
    Pipeline pipeline = probePipeline(parameters);
    pipeline.memoryBudget(makeMemoryBudget(std::numeric_limits<int64_t>::max()));
    try {
        pipeline.validate();
        FAIL() << "validate() accepted a state that saturates int64";
    } catch (const InvalidArgumentError& e) {
        EXPECT_TRUE(contains(e.what(), "accumulated state")) << e.what();
    }
}

TEST(AccumulatedStateOver, DefaultIsZero) {
    const PlainOperation plain;
    EXPECT_EQ(plain.accumulatedStateBytesOver(1 << 20, 1), 0);
    registerPixelOperations();
    EXPECT_EQ(OperationCatalog::instance().accumulatedStateBytesOver("pixel.threshold_otsu", 1 << 20, 1), 0);
}
