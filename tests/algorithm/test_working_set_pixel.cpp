// Requirements: UR-EXE-2, UR-ALG-8, UR-PIX-10, UR-PIX-11, UR-PIX-12, UR-SEG-20
#include <slideio/processor/algorithm/pixel/colour.hpp>
#include <slideio/processor/algorithm/pixel/convert.hpp>
#include <slideio/processor/algorithm/pixel/from_auxiliary.hpp>
#include <slideio/processor/algorithm/pixel/texture.hpp>
#include <slideio/processor/algorithm/pixel/threshold.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>

#include <slideio/processor/core/block_view.hpp>

#include <algorithm/support/allocation_meter.hpp>
#include <algorithm/support/working_set_check.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/pipeline_impl.hpp>
#include <pipeline/detail/run_plan.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

using ts::createOperation;
using ts::declaredWorkingSet;
using ts::expectApplyBounded;
using ts::expectGlobalBounded;
using ts::kAllDataTypes;

OperationPtr create(const char* name, const OperationParameters& parameters) {
    return createOperation(name, parameters);
}

OperationParameters otsuRange(int64_t binCount) {
    OperationParameters p;
    p.setDouble("histogramMinimum", -1000.0).setDouble("histogramMaximum", 1000.0).setInt("binCount", binCount);
    return p;
}

// The histogram-threshold operations sharing Otsu's declarations.
const char* const kHistogramThresholds[] = {"pixel.threshold_otsu", "pixel.threshold_multi_otsu",
                                            "pixel.threshold_percentile"};

// @p parameters made valid for @p name: five classes for the multi-class one,
// the largest search scratch.
OperationParameters forThreshold(const std::string& name, OperationParameters parameters) {
    if (name == "pixel.threshold_multi_otsu") {
        parameters.setInt("classes", 5);
    }
    return parameters;
}

} // namespace

TEST(WorkingSetPixel, DeclarationsBoundTheMeasuredPeak) {
    // pixel.threshold_fixed: default and the far ends of its value, either direction.
    for (DataType type : kAllDataTypes) {
        expectApplyBounded("threshold_fixed default",
                           [] { return create("pixel.threshold_fixed", OperationParameters()); }, {type});
        expectApplyBounded("threshold_fixed extreme",
                           [] { return makeFixedThreshold(-1e300, ThresholdDirection::Below); }, {type});
    }

    // pixel.convert_type: every source to every target, saturating (overflow
    // counted, no error) under every rounding.
    for (DataType source : kAllDataTypes) {
        expectApplyBounded("convert_type default",
                           [] { return create("pixel.convert_type", OperationParameters()); }, {source});
        for (DataType target : kAllDataTypes) {
            expectApplyBounded(std::string("convert_type to ") + dataTypeName(target),
                               [target] { return makeTypeConvert(target, RoundingMode::Ceil, OverflowMode::Saturate); },
                               {source});
        }
    }

    // pixel.colour_convert: every conversion its inputs allow.
    const ColourSpace spaces[] = {ColourSpace::Rgb, ColourSpace::Grey, ColourSpace::Hsv, ColourSpace::Lab};
    for (ColourSpace from : spaces) {
        for (ColourSpace to : spaces) {
            if (from == to) {
                continue;
            }
            const auto make = [from, to] { return makeColourConvert(from, to); };
            const std::string label = "colour_convert " + std::to_string(static_cast<int32_t>(from)) + " to " +
                                      std::to_string(static_cast<int32_t>(to));
            if (from == ColourSpace::Rgb) {
                expectApplyBounded(label, make, {DataType::Byte, DataType::Byte, DataType::Byte});
            } else if (from == ColourSpace::Grey) {
                expectApplyBounded(label, make, {DataType::Byte});
                expectApplyBounded(label, make, {DataType::Float32});
            } else {
                expectApplyBounded(label, make, {DataType::Float32, DataType::Float32, DataType::Float32});
            }
        }
    }

    // pixel.stain_deconvolution: the default pair and three stains.
    const std::vector<DataType> rgb{DataType::Byte, DataType::Byte, DataType::Byte};
    expectApplyBounded("stain_deconvolution default",
                       [] { return create("pixel.stain_deconvolution", OperationParameters()); }, rgb);
    expectApplyBounded("stain_deconvolution three stains",
                       [] {
                           OperationParameters p;
                           const double v[] = {0.65, 0.70, 0.29, 0.07, 0.99, 0.11, 0.27, 0.57, 0.78};
                           p.setDoubleArray("vectors", v, 9);
                           return create("pixel.stain_deconvolution", p);
                       },
                       rgb);

    // pixel.threshold_otsu: one bin per value on the types binned so, and the
    // largest bin count with a range on every type.
    // The same for the multi-class (five classes) and percentile operations.
    for (const std::string name : kHistogramThresholds) {
        for (DataType type : {DataType::Byte, DataType::Int8, DataType::UInt16, DataType::Int16}) {
            expectGlobalBounded(name + " default",
                                [name] { return create(name.c_str(), forThreshold(name, OperationParameters())); },
                                {type});
        }
        for (DataType type : kAllDataTypes) {
            expectGlobalBounded(name + " 1048576 bins",
                                [name] { return create(name.c_str(), forThreshold(name, otsuRange(1048576))); },
                                {type});
        }
    }

    // pixel.threshold_adaptive: the default window and the largest, Gaussian.
    for (DataType type : kAllDataTypes) {
        if (type == DataType::Int64 || type == DataType::UInt64) {
            continue; // Int64 and UInt64 are not supported.
        }
        expectApplyBounded("threshold_adaptive default",
                           [] { return create("pixel.threshold_adaptive", OperationParameters()); }, {type});
        expectApplyBounded("threshold_adaptive 1025 Gaussian",
                           [] { return makeAdaptiveThreshold(AdaptiveMethod::Gaussian, 1025, 2.0,
                                                             ThresholdDirection::Above); },
                           {type});
    }

    // The apply() helper of the shared harness agrees on a type it can encode.
    const OperationPtr adaptive = create("pixel.threshold_adaptive", OperationParameters());
    const int64_t harnessPeak = ts::measureApplyPeak(*adaptive, {DataType::Float32}, {0}, 64, 64,
                                                     [](int32_t, int64_t x, int64_t y) { return double(x ^ y); });
    EXPECT_LE(harnessPeak, declaredWorkingSet(*adaptive, 64, 64));
}

// The default figures, and every family at the most levels, the largest window
// and seven distances.
TEST(WorkingSetPixel, TextureBoundedOnThePattern) {
    expectApplyBounded("texture default", [] { return create("pixel.texture", OperationParameters()); },
                       {DataType::Byte});
    // The pattern fills few levels of this range, so the matrices are sparse and
    // their statistics quick. What is allocated does not depend on the samples.
    expectApplyBounded("texture 64 levels, window 63, 7 distances",
                       [] {
                           return makePixelTexture(PixelTextureParameters()
                                                       .features("haralick,lbp,entropy,localStdDev")
                                                       .levels(64)
                                                       .windowPx(63)
                                                       .distancesPx("1,2,4,8,16,32,62")
                                                       .range(-10000.0, 10000.0));
                       },
                       {DataType::Float32});
}

// Many channels in one tile, each with a tiny histogram: the per-call figure
// stays a bound however many channels the tile has, since checking that they
// are distinct allocates nothing.
TEST(WorkingSetPixel, OtsuBoundedOverManyChannels) {
    OperationParameters p;
    p.setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0).setInt("binCount", 2);
    const std::vector<DataType> planes(64, DataType::Float64);
    expectGlobalBounded("threshold_otsu 64 channels, 2 bins", [p] { return create("pixel.threshold_otsu", p); },
                        planes);
}

namespace {

// One 64 x 64 tile of one plane of @p type, filled so that many bins are hit.
std::vector<uint8_t> otsuTilePlane(DataType type) {
    constexpr int64_t kSide = 64;
    std::vector<uint8_t> bytes(static_cast<size_t>(kSide * kSide * dataTypeSizeBytes(type)));
    for (int64_t i = 0; i < kSide * kSide; ++i) {
        const int64_t v = (i * 37) % 997;
        if (type == DataType::Byte) {
            bytes[static_cast<size_t>(i)] = static_cast<uint8_t>(v);
        } else if (type == DataType::UInt16) {
            const auto s = static_cast<uint16_t>(v * 61);
            std::memcpy(&bytes[static_cast<size_t>(i * 2)], &s, 2);
        } else {
            const auto s = static_cast<float>(v - 500);
            std::memcpy(&bytes[static_cast<size_t>(i * 4)], &s, 4);
        }
    }
    return bytes;
}

// accumulate()s one tile of @p planes planes of @p type into @p op, one call
// per plane as the framework makes them.
void accumulateOtsuTile(Operation& op, DataType type, int32_t planes) {
    constexpr int64_t kSide = 64;
    std::vector<uint8_t> bytes = otsuTilePlane(type);
    for (int32_t plane = 0; plane < planes; ++plane) {
        BlockPlane blockPlane{bytes.data(), type, kSide * dataTypeSizeBytes(type), plane};
        const BlockView input(kSide, kSide, Rect64{0, 0, kSide, kSide}, 0, &blockPlane, 1);
        detail::OperationContextState state;
        state.input = &input;
        state.output = nullptr;
        state.level = 0;
        state.tileRectAtLevel = state.tileRect = Rect64{0, 0, kSide, kSide};
        state.haloRectAtLevel = state.haloRect = Rect64{0, 0, kSide, kSide};
        state.levelScale = 1.0;
        state.tileIndex = 0;
        const auto context = detail::OperationContextAccess::make(std::move(state));
        op.accumulate(*context);
    }
}

void expectOtsuStateBounded(const std::string& name, const char* label, DataType type, int32_t planes,
                            const OperationParameters& parameters) {
    const OperationPtr run = create(name.c_str(), parameters);
    const int64_t declared = run->accumulatedStateBytes(planes);
    int64_t held = 0;
    {
        ts::AllocationMeter meter;
        for (int32_t tile = 0; tile < 3; ++tile) {
            const int64_t before = meter.liveBytes();
            const OperationPtr tileInstance = create(name.c_str(), parameters);
            accumulateOtsuTile(*tileInstance, type, planes);
            EXPECT_LE(meter.liveBytes() - before, declared) << label << ": a tile instance, after accumulate()";
            run->combine(*tileInstance);
        }
        held = meter.liveBytes();
        EXPECT_LE(held, declared) << label << ": the run instance, after combine()";
    }
    // Finalising copies one channel's counts at a time and runs the rule's
    // search on them: what the run instance holds plus that peak is within
    // the declaration too.
    ts::AllocationMeter finalising;
    run->finalizeAccumulation();
    EXPECT_LE(held + finalising.peakBytes(), declared) << label << ": the run instance, finalising";
    EXPECT_GT(declared, 0) << label;
}

} // namespace

// What an instance holds between calls, after accumulate() on its tiles and
// after combine() with the others, is within its declaration, and so is the
// run instance while it finalises.
TEST(WorkingSetPixel, OtsuStateBoundsTheMeasuredState) {
    for (const std::string name : kHistogramThresholds) {
        SCOPED_TRACE(name);
        expectOtsuStateBounded(name, "Byte, 4 planes", DataType::Byte, 4, forThreshold(name, OperationParameters()));
        expectOtsuStateBounded(name, "UInt16, 3 planes", DataType::UInt16, 3,
                               forThreshold(name, OperationParameters()));
        expectOtsuStateBounded(name, "Float32, 2 planes, 1048576 bins", DataType::Float32, 2,
                               forThreshold(name, otsuRange(1048576)));
    }
}

// The catalog answers an operation's state before constructing anything, as
// the default-parameter instance does.
TEST(WorkingSetPixel, CatalogMirrorsOtsuState) {
    for (const std::string name : kHistogramThresholds) {
        const OperationPtr instance = create(name.c_str(), OperationParameters());
        for (int32_t planes : {1, 2, 4}) {
            const int64_t viaCatalog = OperationCatalog::instance().accumulatedStateBytes(name.c_str(), planes);
            EXPECT_GT(viaCatalog, 0) << name;
            EXPECT_EQ(viaCatalog, instance->accumulatedStateBytes(planes)) << name;
        }
    }
}

// A ceiling that holds a tile's buffers and the packed samples but not the
// histograms refuses the run before it starts, naming the operation.
TEST(WorkingSetPixel, OtsuRefusedWhenItsBinsDoNotFit) {
    auto source = std::make_shared<ts::SyntheticSource>(
        std::vector<ts::SyntheticLevel>{{1000, 800, 0, 0}},
        std::vector<slideio::DataType>{slideio::DataType::DT_Byte}, [](int, int64_t, int64_t) { return 0.0; });
    const auto scene = ts::makeSyntheticScene(source);
    const Configuration config =
        ConfigurationBuilder().tileSize(64, 64).tileSizeFromSlide(false).workerCount(2).build();
    PipelineSpec spec;
    spec.operation("pixel.threshold_otsu", otsuRange(1048576));

    Pipeline measured(scene, config, spec);
    measured.validate();
    const int64_t tileBytes = detail::PipelineAccess::plan(measured).tileBytes;
    const OperationPtr otsu = create("pixel.threshold_otsu", otsuRange(1048576));
    const int64_t perTile = otsu->workingSetBytesPerTile();
    ASSERT_GE(perTile, int64_t(16) * 1048576);
    const int64_t buffersAndSamples = tileBytes - perTile;

    Pipeline refused(scene, config, spec);
    refused.memoryBudget(makeMemoryBudget(buffersAndSamples + perTile / 2));
    std::string message;
    try {
        refused.validate();
    } catch (const InvalidArgumentError& e) {
        message = e.what();
    }
    EXPECT_NE(message.find("pixel.threshold_otsu"), std::string::npos) << message;
    EXPECT_NE(message.find("above the memory ceiling"), std::string::npos) << message;

    Pipeline fits(scene, config, spec);
    // The tile, the operation's state and one more instance of it.
    fits.memoryBudget(makeMemoryBudget(tileBytes + 2 * otsu->accumulatedStateBytes(1)));
    EXPECT_NO_THROW(fits.validate());
    EXPECT_EQ(source->readCount(), 0);
}

// Copying a bound raster takes no memory of its own: nothing is allocated, at
// any type and tile size, under a binding name too long for a string's inline
// buffer.
TEST(FromAuxiliary, WorkingSetIsZero) {
    const std::string name = "a binding name longer than any inline buffer";
    for (const DataType type : kAllDataTypes) {
        for (const int64_t tile : ts::kWorkingSetTileSizes) {
            SCOPED_TRACE(std::string(dataTypeName(type)) + ", tile " + std::to_string(tile));
            const OperationPtr op = makeFromAuxiliary(name.c_str(), type);
            const size_t samples = static_cast<size_t>(tile * tile);
            const ts::WorkingSetAuxiliary raster{
                name, type, std::vector<uint8_t>(samples * static_cast<size_t>(dataTypeSizeBytes(type)), uint8_t{1})};
            EXPECT_EQ(declaredWorkingSet(*op, tile, tile), 0);
            EXPECT_EQ(ts::measureWorkingSetPeakOn(*op, {DataType::Byte}, {std::vector<uint8_t>(samples)}, tile, tile,
                                                  ts::WorkingSetCall::Apply, &raster),
                      0);
        }
    }
}

// Every operation, operand and output type computes sample by sample, straight
// from the input and the operand to the output: nothing is allocated, a long
// binding name included.
TEST(Math, WorkingSetIsDeclared) {
    const std::string name = "a binding name longer than any inline buffer";
    for (const char* operation : {"Add", "Subtract", "Multiply", "Divide", "Minimum", "Maximum", "Invert", "Log",
                                  "Exp", "Abs", "Clip", "Scale"}) {
        for (const char* operand : {"Constant", "Plane", "Auxiliary"}) {
            for (const char* outputType : {"Same", "Float32", "Float64"}) {
                for (const DataType type : kAllDataTypes) {
                    const bool floatingInput =
                        type == DataType::Float16 || type == DataType::Float32 || type == DataType::Float64;
                    const bool needsFloating = std::string(operation) == "Log" || std::string(operation) == "Exp";
                    if (needsFloating && !floatingInput && std::string(outputType) == "Same") {
                        continue; // refused
                    }
                    for (const int64_t tile : ts::kWorkingSetTileSizes) {
                        SCOPED_TRACE(std::string(operation) + ", " + operand + ", " + outputType + ", " +
                                     dataTypeName(type) + ", tile " + std::to_string(tile));
                        OperationParameters p;
                        p.setString("operation", operation).setString("operand", operand);
                        p.setString("auxiliaryName", name.c_str()).setString("outputType", outputType);
                        const OperationPtr op = create("pixel.math", p);
                        const size_t samples = static_cast<size_t>(tile * tile);
                        const std::vector<uint8_t> plane(samples * static_cast<size_t>(dataTypeSizeBytes(type)),
                                                         uint8_t{1});
                        const ts::WorkingSetAuxiliary raster{name, DataType::Byte,
                                                             std::vector<uint8_t>(samples, uint8_t{1})};
                        EXPECT_EQ(declaredWorkingSet(*op, tile, tile), 0);
                        EXPECT_EQ(ts::measureWorkingSetPeakOn(*op, {type, type}, {plane, plane}, tile, tile,
                                                              ts::WorkingSetCall::Apply, &raster),
                                  0);
                    }
                }
            }
        }
    }
}

// Both passes' calls and what an instance holds between them stay within the
// declarations; Fixed has no pass and allocates nothing.
TEST(Rescale, AccumulatedStateIsDeclared) {
    const auto modeBag = [](const char* mode) { return OperationParameters().setString("mode", mode); };
    const auto percentileRange = [](int64_t binCount) {
        return otsuRange(binCount).setString("mode", "Percentile");
    };
    for (const DataType type : kAllDataTypes) {
        expectGlobalBounded("rescale MinMax", [] { return create("pixel.rescale", OperationParameters()); }, {type});
        expectGlobalBounded("rescale 1048576 bins",
                            [percentileRange] { return create("pixel.rescale", percentileRange(1048576)); }, {type});
        const auto makeFixed = [modeBag] {
            return create("pixel.rescale", modeBag("Fixed").setDouble("inputLow", 0.0).setDouble("inputHigh", 9.0));
        };
        EXPECT_EQ(declaredWorkingSet(*makeFixed(), 64, 64), 0);
        EXPECT_EQ(makeFixed()->accumulatedStateBytes(3), 0);
        expectApplyBounded("rescale Fixed", makeFixed, {type});
    }
    for (const DataType type : {DataType::Byte, DataType::Int8, DataType::UInt16, DataType::Int16}) {
        expectGlobalBounded("rescale Percentile", [modeBag] { return create("pixel.rescale", modeBag("Percentile")); },
                            {type});
    }
    expectGlobalBounded("rescale 64 channels, 2 bins",
                        [percentileRange] { return create("pixel.rescale", percentileRange(2)); },
                        std::vector<DataType>(64, DataType::Float64));

    expectOtsuStateBounded("pixel.rescale", "MinMax, Byte, 1 plane", DataType::Byte, 1, OperationParameters());
    expectOtsuStateBounded("pixel.rescale", "MinMax, Float32, 64 planes", DataType::Float32, 64,
                           OperationParameters());
    expectOtsuStateBounded("pixel.rescale", "Percentile, UInt16, 3 planes", DataType::UInt16, 3,
                           modeBag("Percentile"));
    expectOtsuStateBounded("pixel.rescale", "Percentile, Float32, 64 planes, 2 bins", DataType::Float32, 64,
                           percentileRange(2));
    expectOtsuStateBounded("pixel.rescale", "Percentile, Float32, 2 planes, 1048576 bins", DataType::Float32, 2,
                           percentileRange(1048576));

    const OperationPtr instance = create("pixel.rescale", OperationParameters());
    for (const int32_t planes : {1, 2, 4}) {
        EXPECT_EQ(OperationCatalog::instance().accumulatedStateBytes("pixel.rescale", planes),
                  instance->accumulatedStateBytes(planes));
    }
}
