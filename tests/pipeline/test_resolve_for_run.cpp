// Requirements: UR-EXE-2, UR-EXT-4
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>

#include <pipeline/detail/pipeline_impl.hpp>
#include <pipeline/detail/run_plan.hpp>
#include <pipeline/test_support/executor_support.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>
#include <pipeline/test_support/test_operations.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kProbeName = "test.resolveForRun";
constexpr const char* kResolvedKey = "resolvedPixels";

// What the probes record: the resolutions their hooks were given and the resolved
// value of every instance that accumulated a tile.
std::mutex recordMutex;
std::vector<RunResolution> recordedResolutions;
std::vector<int64_t> recordedPixels;

void clearRecords() {
    const std::lock_guard<std::mutex> lock(recordMutex);
    recordedResolutions.clear();
    recordedPixels.clear();
}

// "test.resolveForRun": Joint, global context, no halo, Byte. resolveForRun writes the
// level pixels into "resolvedPixels" unless the bag already has it; with "refuse" set,
// it refuses the run. Each instance reads "resolvedPixels" from its bag (-1 when absent)
// and accumulate records it.
class ResolvingOperation : public Operation {
public:
    explicit ResolvingOperation(const OperationParameters& parameters) : parameters_(parameters) {
        parameters_.getInt(kResolvedKey, resolvedPixels_);
    }
    const char* name() const override { return kProbeName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}
    bool needsGlobalContext() const override { return true; }
    void accumulate(const OperationContext&) override {
        const std::lock_guard<std::mutex> lock(recordMutex);
        recordedPixels.push_back(resolvedPixels_);
    }
    void resolveForRun(const RunResolution& resolution) override {
        int64_t refuse = 0;
        if (parameters_.getInt("refuse", refuse) && refuse != 0) {
            throw InvalidArgumentError("probe: refused");
        }
        int64_t existing = 0;
        if (parameters_.getInt(kResolvedKey, existing)) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(recordMutex);
            recordedResolutions.push_back(resolution);
        }
        parameters_.setInt(kResolvedKey, resolution.levelPixels);
        resolvedPixels_ = resolution.levelPixels;
    }

private:
    OperationParameters parameters_;
    int64_t resolvedPixels_ = -1;
};

void registerProbe() {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered(kProbeName)) {
        catalog.registerFactory(std::make_shared<ts::PrototypeFactory>(
            [](const OperationParameters& p) -> OperationPtr { return std::make_shared<ResolvingOperation>(p); },
            "Definition: a probe that resolves its level pixels into its bag", "O(1)"));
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

TEST(ResolveForRun, ValidateResolvesAndExposesTheBag) {
    Pipeline pipeline = probePipeline();
    pipeline.validate();
    int64_t resolved = 0;
    ASSERT_TRUE(pipeline.resolvedParameters(0).getInt(kResolvedKey, resolved));
    EXPECT_EQ(resolved, 6000);
    int64_t untouched = 0;
    EXPECT_FALSE(pipeline.spec().operationParameters(0).getInt(kResolvedKey, untouched));
}

TEST(ResolveForRun, TileInstancesAreCreatedFromTheResolvedBag) {
    clearRecords();
    Pipeline pipeline = probePipeline();
    ts::FlushLog log;
    ts::LoggingObjectSink objects(log);
    pipeline.runInto(objects, nullptr, CancellationToken());
    const std::lock_guard<std::mutex> lock(recordMutex);
    ASSERT_EQ(recordedPixels.size(), 8u);
    for (int64_t pixels : recordedPixels) {
        EXPECT_EQ(pixels, 6000);
    }
    // The run's own fresh instance comes from the resolved bag too.
    const OperationPtr& runInstance = detail::PipelineAccess::impl(pipeline).lastRunOperations.at(0);
    int64_t resolved = 0;
    ASSERT_TRUE(runInstance->parameters().getInt(kResolvedKey, resolved));
    EXPECT_EQ(resolved, 6000);
}

TEST(ResolveForRun, ResolutionSeesTheGridAndTheBudget) {
    clearRecords();
    const int64_t ceiling = int64_t(1) << 30;
    Pipeline pipeline = probePipeline();
    pipeline.memoryBudget(makeMemoryBudget(ceiling));
    pipeline.validate();
    const detail::RunPlan& plan = detail::PipelineAccess::plan(pipeline);
    const std::lock_guard<std::mutex> lock(recordMutex);
    ASSERT_EQ(recordedResolutions.size(), 1u);
    const RunResolution& resolution = recordedResolutions.front();
    EXPECT_EQ(resolution.level, 0);
    EXPECT_EQ(resolution.levelPixels, 6000);
    EXPECT_EQ(resolution.tileWidth, 32);
    EXPECT_EQ(resolution.tileHeight, 32);
    // No halo: the 4 x 2 grid's tiles cover the level once; the largest is 32 x 32.
    EXPECT_EQ(resolution.haloedPixels, 6000);
    EXPECT_EQ(resolution.largestHaloedTileArea, 32 * 32);
    EXPECT_EQ(resolution.planeCount, 1);
    EXPECT_EQ(resolution.stateBudgetBytes, ceiling - plan.tileBytes);
}

TEST(ResolveForRun, RefusalFailsValidate) {
    OperationParameters parameters;
    parameters.setInt("refuse", 1);
    Pipeline pipeline = probePipeline(parameters);
    try {
        pipeline.validate();
        FAIL() << "validate() accepted a refused run";
    } catch (const InvalidArgumentError& e) {
        EXPECT_TRUE(contains(e.what(), "probe: refused")) << e.what();
    }
    EXPECT_THROW(pipeline.analysisLevel(), InvalidArgumentError);
}

TEST(ResolveForRun, ResolvedParametersNeedsAPlan) {
    Pipeline pipeline = probePipeline();
    EXPECT_THROW(pipeline.resolvedParameters(0), InvalidArgumentError);
    pipeline.validate();
    EXPECT_NO_THROW(pipeline.resolvedParameters(0));
    EXPECT_THROW(pipeline.resolvedParameters(1), InvalidArgumentError);
    EXPECT_THROW(pipeline.resolvedParameters(-1), InvalidArgumentError);
}
