// Requirements: UR-PIX-10, UR-ALG-6
//
// Math.WorkingSetIsDeclared is in test_working_set_pixel.cpp, whose executable
// meters operator new.
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/detail/sample_codec.hpp>
#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "pixel.math";
// The name runEagerAll() binds its raster under.
constexpr const char* kBinding = "anchors";
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr const char* const kOperations[] = {"Add",     "Subtract", "Multiply", "Divide", "Minimum", "Maximum",
                                             "Invert",  "Log",      "Exp",      "Abs",    "Clip",    "Scale"};
constexpr DataType kTypes[] = {DataType::Byte,   DataType::Int8,  DataType::UInt16,  DataType::Int16,
                               DataType::UInt32, DataType::Int32, DataType::UInt64,  DataType::Int64,
                               DataType::Float16, DataType::Float32, DataType::Float64};

bool isFloating(DataType type) {
    return type == DataType::Float16 || type == DataType::Float32 || type == DataType::Float64;
}

bool isTranscendental(const std::string& operation) { return operation == "Exp" || operation == "Log"; }

OperationParameters bagOf(const std::string& operation) {
    OperationParameters p;
    p.setString("operation", operation.c_str());
    return p;
}

OperationPtr create(const OperationParameters& p) { return OperationCatalog::instance().create(kName, p); }

// The error of creating the operation; "" when it is created.
std::string rejection(const OperationParameters& p) {
    try {
        create(p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

void expectContains(const std::string& text, const std::string& part) {
    EXPECT_NE(text.find(part), std::string::npos) << "\"" << text << "\" lacks \"" << part << "\"";
}

// The lowest and highest value of @p type, as doubles.
std::pair<double, double> rangeOf(DataType type) {
    switch (type) {
    case DataType::Byte: return {0.0, 255.0};
    case DataType::Int8: return {-128.0, 127.0};
    case DataType::UInt16: return {0.0, 65535.0};
    case DataType::Int16: return {-32768.0, 32767.0};
    case DataType::UInt32: return {0.0, 4294967295.0};
    case DataType::Int32: return {-2147483648.0, 2147483647.0};
    case DataType::UInt64: return {0.0, 0x1p64};
    case DataType::Int64: return {-0x1p63, 0x1p63};
    case DataType::Float16: return {-65504.0, 65504.0};
    case DataType::Float32: return {-double{FLT_MAX}, double{FLT_MAX}};
    default: return {-DBL_MAX, DBL_MAX};
    }
}

// The reference: the operation in double on one sample.
double evaluate(const std::string& operation, double x, double operand, double c1, double c2, DataType input) {
    if (operation == "Add") return x + operand;
    if (operation == "Subtract") return x - operand;
    if (operation == "Multiply") return x * operand;
    if (operation == "Divide") return operand == 0.0 ? 0.0 : x / operand;
    if (operation == "Minimum") return std::min(x, operand);
    if (operation == "Maximum") return std::max(x, operand);
    if (operation == "Invert") return (isFloating(input) ? 1.0 : rangeOf(input).second) - x;
    if (operation == "Log") return std::log(std::max(x, DBL_MIN));
    if (operation == "Exp") return std::exp(x);
    if (operation == "Abs") return std::fabs(x);
    if (operation == "Clip") return std::min(std::max(x, c1), c2);
    return x * c1 + c2; // Scale
}

// What a @p type sample holds for the result @p v of a finite input: rounded half
// away from zero in an integral type, and never beyond the type's range.
double stored(double v, DataType type) {
    const auto [low, high] = rangeOf(type);
    if (!isFloating(type)) {
        const double whole = std::trunc(v);
        v = std::fabs(v - whole) >= 0.5 ? whole + std::copysign(1.0, v) : whole;
    } else if (type == DataType::Float32 && std::fabs(v) <= high) {
        v = static_cast<double>(static_cast<float>(v));
    } else if (type == DataType::Float16 && std::fabs(v) < 65520.0) {
        v = detail::decodeBinary16(detail::encodeBinary16(v));
    }
    return std::min(std::max(v, low), high);
}

// Equal, or for Exp and Log within a few units in the last place: the test's
// call of the mathematical library may be compiled another way.
bool matches(double actual, double expected, DataType type, bool transcendental) {
    if (actual == expected) {
        return true;
    }
    const double epsilon = type == DataType::Float16 ? 0x1p-10 : type == DataType::Float32 ? 0x1p-23 : 0x1p-52;
    return transcendental && std::fabs(actual - expected) <= 2.0 * epsilon * std::fabs(expected);
}

// One row of @p values as @p type samples, saturated to the type; Float16 included.
ts::Image rowOf(DataType type, const std::vector<double>& values) {
    ts::Image image;
    image.width = static_cast<int64_t>(values.size());
    image.height = 1;
    image.types = {type};
    std::vector<uint8_t> bytes(values.size() * static_cast<size_t>(dataTypeSizeBytes(type)));
    for (size_t i = 0; i < values.size(); ++i) {
        bool overflowed = false;
        detail::writeSample(bytes.data(), static_cast<int64_t>(i), type,
                            detail::Sample{detail::Sample::Kind::Float, 0, 0, values[i]}, RoundingMode::Nearest,
                            OverflowMode::Saturate, overflowed);
    }
    image.planes = {std::move(bytes)};
    return image;
}

ts::Image applyTo(const OperationParameters& p, const ts::Image& row) {
    return ts::applyDirectRaw(*create(p), row.types, {0}, row.width, row.height, row.planes);
}

// The samples the operation makes of one row of @p values of @p type.
std::vector<double> applyRow(const OperationParameters& p, DataType type, const std::vector<double>& values) {
    const ts::Image out = applyTo(p, rowOf(type, values));
    std::vector<double> samples;
    for (int64_t x = 0; x < out.width; ++x) {
        samples.push_back(out.at(0, x, 0));
    }
    return samples;
}

// A level-0 Float32 raster computed from value(plane, x, y).
class FunctionRaster : public TileRasterSource {
public:
    using Value = std::function<double(int32_t, int64_t, int64_t)>;
    FunctionRaster(int32_t planes, Value value) : planes_(planes), value_(std::move(value)) {}

    void fillTile(BlockView& out) override {
        const Rect64 rect = out.slideRect();
        for (int32_t p = 0; p < out.planeCount(); ++p) {
            for (int64_t y = 0; y < out.height(); ++y) {
                auto* row = reinterpret_cast<float*>(static_cast<uint8_t*>(out.planeData(p)) +
                                                     y * out.planeRowStrideBytes(p));
                for (int64_t x = 0; x < out.width(); ++x) {
                    row[x] = static_cast<float>(value_(p, rect.x + x, rect.y + y));
                }
            }
        }
    }
    DataType planeType() const override { return DataType::Float32; }
    int32_t planeCount() const override { return planes_; }

private:
    int32_t planes_;
    Value value_;
};

constexpr int kWidth = 37;
constexpr int kHeight = 29;

double scenePixel(int channel, int64_t x, int64_t y) {
    return static_cast<double>((x * 7 + y * 13 + channel * 50) % 251);
}

double rasterPixel(int32_t plane, int64_t x, int64_t y) {
    return static_cast<double>((x + 2 * y) % 5) * 0.75 + plane;
}

ts::Image runOver(const OperationParameters& p, int32_t tileSize, TileRasterSource* raster = nullptr,
                  slideio::DataType type = slideio::DataType::DT_Byte) {
    PipelineSpec spec;
    spec.then(create(p));
    const auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {type, type, type}, scenePixel);
    return ts::runEagerAll(scene, spec, tileSize, 4, raster).raster;
}

// The error of a run; "" when it succeeds.
std::string runError(const OperationParameters& p, TileRasterSource* raster = nullptr) {
    try {
        runOver(p, 16, raster);
    } catch (const ProcessorError& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST(Math, EveryOperationMatchesADoubleReferenceOnEveryType) {
    const std::vector<double> values = {0,    1,     2,     3,    5,    7,     100,  127,  128,   200,  255,  1000,
                                        -1,   -3,    -5,    -127, -128, -1000, 4e4,  7e4,  3e9,   -3e9, 2e19, -2e19,
                                        0.25, 0.5,   -0.5,  1e-3, 10.75, 65504};
    // The two constants: as operand, as bounds and as gain and offset.
    const std::vector<std::pair<double, double>> constants = {{2.5, 90.25}, {-0.5, 3.0}, {0.0, 0.0}, {-300.5, 70000.5}};
    for (const DataType type : kTypes) {
        const ts::Image in = rowOf(type, values);
        for (const char* outputType : {"Same", "Float32", "Float64"}) {
            const DataType target = std::string(outputType) == "Same"      ? type
                                    : std::string(outputType) == "Float32" ? DataType::Float32
                                                                           : DataType::Float64;
            for (const std::string operation : kOperations) {
                if (isTranscendental(operation) && !isFloating(target)) {
                    continue; // refused: LogOnZeroAndExpOverflowSaturate
                }
                for (const auto& [c1, c2] : constants) {
                    SCOPED_TRACE(operation + " on " + dataTypeName(type) + " to " + outputType + ", constants " +
                                 std::to_string(c1) + " and " + std::to_string(c2));
                    const ts::Image out = applyTo(bagOf(operation)
                                                      .setDouble("constant", c1)
                                                      .setDouble("constant2", c2)
                                                      .setString("outputType", outputType),
                                                  in);
                    ASSERT_EQ(out.types, std::vector<DataType>{target});
                    for (int64_t x = 0; x < in.width; ++x) {
                        const double sample = in.at(0, x, 0);
                        const double expected = stored(evaluate(operation, sample, c1, c1, c2, type), target);
                        EXPECT_TRUE(matches(out.at(0, x, 0), expected, target, isTranscendental(operation)))
                            << "sample " << sample << ": " << out.at(0, x, 0) << ", expected " << expected;
                    }
                }
            }
        }
    }

    // Halves go away from zero, not to even.
    EXPECT_EQ(applyRow(bagOf("Multiply").setDouble("constant", 0.5), DataType::Int16, {1, 3, 5, -1, -3, -5}),
              (std::vector<double>{1, 2, 3, -1, -2, -3}));
    // Results beyond the type stop at its ends.
    EXPECT_EQ(applyRow(bagOf("Add").setDouble("constant", 100), DataType::Byte, {200, 10}),
              (std::vector<double>{255, 110}));
    EXPECT_EQ(applyRow(bagOf("Subtract").setDouble("constant", 100), DataType::Byte, {20, 110}),
              (std::vector<double>{0, 10}));
    EXPECT_EQ(applyRow(bagOf("Abs"), DataType::Int8, {-128, -5}), (std::vector<double>{127, 5}));

    // A NaN sample stays NaN whatever the operation, a division by zero apart.
    for (const std::string operation : kOperations) {
        const OperationParameters p = bagOf(operation).setDouble("constant", 1).setDouble("constant2", 2);
        for (const DataType type : {DataType::Float16, DataType::Float32, DataType::Float64}) {
            EXPECT_TRUE(std::isnan(applyRow(p, type, {kNaN}).front())) << operation << " " << dataTypeName(type);
        }
    }

    // Creation: the defaults, and the refusals naming the key.
    const OperationPtr byDefault = create(bagOf("Add"));
    const OperationParameters& bag = byDefault->parameters();
    EXPECT_EQ(bag.count(), 8);
    EXPECT_STREQ(bag.getString("operand", nullptr), "Constant");
    EXPECT_STREQ(bag.getString("auxiliaryName", nullptr), "");
    EXPECT_STREQ(bag.getString("outputType", nullptr), "Same");
    EXPECT_EQ(byDefault->arity(), ChannelArity::Joint);
    EXPECT_TRUE(byDefault->requiresUniformTypes());
    EXPECT_EQ(byDefault->outputPlaneCount(3), 3);
    expectContains(rejection(OperationParameters()), "pixel.math: parameter 'operation' is required");
    expectContains(rejection(bagOf("Modulo")), "'operation'");
    expectContains(rejection(bagOf("Add").setString("operand", "Raster")), "'operand'");
    expectContains(rejection(bagOf("Add").setString("outputType", "Byte")), "'outputType'");
    expectContains(rejection(bagOf("Add").setInt("plane", -1)), "'plane'");
    expectContains(rejection(bagOf("Add").setInt("auxiliaryPlane", int64_t{1} << 32)), "'auxiliaryPlane'");
    expectContains(rejection(bagOf("Add").setInt("constant3", 1)), "constant3");
    expectContains(rejection(bagOf("Clip").setDouble("constant", 5)), "'constant2'");
}

TEST(Math, PlaneAndAuxiliaryOperands) {
    FunctionRaster raster(2, rasterPixel);
    const auto check = [](const ts::Image& out, const std::function<double(int32_t, int64_t, int64_t)>& expected) {
        ASSERT_EQ(out.types, std::vector<DataType>(3, DataType::Float64));
        for (int32_t p = 0; p < 3; ++p) {
            for (int64_t y = 0; y < kHeight; ++y) {
                for (int64_t x = 0; x < kWidth; ++x) {
                    ASSERT_EQ(out.at(p, x, y), expected(p, x, y)) << p << ", " << x << ", " << y;
                }
            }
        }
    };
    for (const std::string operation : {"Add", "Subtract", "Multiply", "Divide", "Minimum", "Maximum"}) {
        const OperationParameters base = bagOf(operation).setString("outputType", "Float64");
        // Each plane of the operand in turn, given to every plane, itself included.
        for (int32_t plane = 0; plane < 3; ++plane) {
            SCOPED_TRACE(operation + ", plane " + std::to_string(plane));
            OperationParameters p = base;
            p.setString("operand", "Plane").setInt("plane", plane);
            check(runOver(p, 16), [&](int32_t at, int64_t x, int64_t y) {
                return evaluate(operation, scenePixel(at, x, y), scenePixel(plane, x, y), 0, 0, DataType::Byte);
            });
        }
        for (int32_t plane = 0; plane < 2; ++plane) {
            SCOPED_TRACE(operation + ", auxiliary plane " + std::to_string(plane));
            OperationParameters p = base;
            p.setString("operand", "Auxiliary").setString("auxiliaryName", kBinding).setInt("auxiliaryPlane", plane);
            check(runOver(p, 16, &raster), [&](int32_t at, int64_t x, int64_t y) {
                return evaluate(operation, scenePixel(at, x, y), rasterPixel(plane, x, y), 0, 0, DataType::Byte);
            });
        }
    }

    // A unary operation ignores the operand, a missing plane or binding included.
    const std::string absent = runError(bagOf("Invert").setString("operand", "Plane").setInt("plane", 9));
    EXPECT_EQ(absent, "");
    EXPECT_EQ(runError(bagOf("Abs").setString("operand", "Auxiliary")), "");

    expectContains(runError(bagOf("Add").setString("operand", "Plane").setInt("plane", 3)),
                   "pixel.math: the input has 3 planes, plane 3 is out of range");

    // The output planes share one type, so an input of mixed types is refused
    // before the run rather than squeezed into its first plane's.
    PipelineSpec spec;
    spec.then(create(bagOf("Add")));
    const auto mixed = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}},
                                              {slideio::DataType::DT_Byte, slideio::DataType::DT_UInt16}, scenePixel);
    EXPECT_THROW(ts::runEager(mixed, spec, 16, 1), ChannelArityError);
}

TEST(Math, DivideByZeroYieldsZeroAndInvertPerTypeFamily) {
    for (const DataType type : kTypes) {
        SCOPED_TRACE(dataTypeName(type));
        for (const double zero : {0.0, -0.0}) {
            EXPECT_EQ(applyRow(bagOf("Divide").setDouble("constant", zero), type, {0, 1, 100}),
                      (std::vector<double>{0, 0, 0}));
        }
    }
    EXPECT_EQ(applyRow(bagOf("Divide"), DataType::Float32, {kNaN, kInf, -kInf}), (std::vector<double>{0, 0, 0}));
    // Zeros of an operand plane: a plane over itself is 1 where it is not 0.
    const ts::Image out = runOver(bagOf("Divide").setString("operand", "Plane"), 16);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_EQ(out.at(0, x, y), scenePixel(0, x, y) == 0.0 ? 0.0 : 1.0);
        }
    }

    EXPECT_EQ(applyRow(bagOf("Invert"), DataType::Byte, {0, 10, 255}), (std::vector<double>{255, 245, 0}));
    EXPECT_EQ(applyRow(bagOf("Invert"), DataType::UInt16, {0, 65535}), (std::vector<double>{65535, 0}));
    EXPECT_EQ(applyRow(bagOf("Invert"), DataType::Int8, {127, 0, -1}), (std::vector<double>{0, 127, 127}));
    // The input type decides, not the output's.
    EXPECT_EQ(applyRow(bagOf("Invert").setString("outputType", "Float32"), DataType::Int8, {127, 0, -1}),
              (std::vector<double>{0, 127, 128}));
    for (const DataType type : {DataType::Float16, DataType::Float32, DataType::Float64}) {
        EXPECT_EQ(applyRow(bagOf("Invert"), type, {0, 0.25, 1, 3}), (std::vector<double>{1, 0.75, 0, -2}));
    }
}

TEST(Math, LogOnZeroAndExpOverflowSaturate) {
    const double lowestLog = std::log(DBL_MIN);
    const std::vector<double> logs = applyRow(bagOf("Log"), DataType::Float64, {0, -5, 1, -kInf, kInf});
    EXPECT_DOUBLE_EQ(logs[0], lowestLog);
    EXPECT_DOUBLE_EQ(logs[1], lowestLog);
    EXPECT_EQ(logs[2], 0.0);
    EXPECT_DOUBLE_EQ(logs[3], lowestLog);
    EXPECT_EQ(logs[4], kInf);
    EXPECT_FLOAT_EQ(static_cast<float>(
                        applyRow(bagOf("Log").setString("outputType", "Float32"), DataType::Byte, {0}).front()),
                    static_cast<float>(lowestLog));

    // A finite sample never becomes infinite; an infinite one stays so.
    EXPECT_EQ(applyRow(bagOf("Exp"), DataType::Float16, {100, 1000, kInf, -kInf}),
              (std::vector<double>{65504, 65504, kInf, 0}));
    EXPECT_EQ(applyRow(bagOf("Exp"), DataType::Float32, {100, 1000, kInf, -kInf}),
              (std::vector<double>{double{FLT_MAX}, double{FLT_MAX}, kInf, 0}));
    EXPECT_EQ(applyRow(bagOf("Exp"), DataType::Float64, {1000, kInf, -kInf}),
              (std::vector<double>{DBL_MAX, kInf, 0}));

    // An integral input needs a floating output: found when the input is seen.
    for (const std::string operation : {"Log", "Exp"}) {
        const std::string problem =
            "pixel.math: operation '" + operation + "' needs a floating outputType for an integral input (plane type ";
        for (const DataType type : kTypes) {
            std::string error;
            try {
                applyRow(bagOf(operation), type, {1});
            } catch (const InvalidArgumentError& e) {
                error = e.what();
            }
            EXPECT_EQ(error, isFloating(type) ? "" : problem + dataTypeName(type) + ")");
        }
        expectContains(runError(bagOf(operation)), problem + "Byte)");
    }
}

TEST(Math, AuxiliaryPlaneOutOfRangeIsNamed) {
    FunctionRaster one(1, rasterPixel);
    FunctionRaster two(2, rasterPixel);
    OperationParameters p = bagOf("Add").setString("operand", "Auxiliary");
    expectContains(rejection(p), "pixel.math: parameter 'auxiliaryName'");

    p.setString("auxiliaryName", kBinding).setInt("auxiliaryPlane", 2);
    expectContains(runError(p, &one), "pixel.math: binding 'anchors' has 1 plane, auxiliaryPlane 2 is out of range");
    expectContains(runError(p, &two), "pixel.math: binding 'anchors' has 2 planes, auxiliaryPlane 2 is out of range");
    EXPECT_EQ(runError(p.setInt("auxiliaryPlane", 1), &two), "");
    expectContains(runError(p.setString("auxiliaryName", "other"), &two),
                   "pixel.math: binding 'other' is not bound");
}

TEST(Math, TiledEqualsUntiled) {
    FunctionRaster raster(2, rasterPixel);
    for (const slideio::DataType type : {slideio::DataType::DT_Byte, slideio::DataType::DT_Float32}) {
        for (const std::string operation : kOperations) {
            for (const char* operand : {"Constant", "Plane", "Auxiliary"}) {
                SCOPED_TRACE(operation + ", " + operand);
                OperationParameters p = bagOf(operation);
                p.setDouble("constant", 1.3).setDouble("constant2", 77.7).setInt("plane", 1).setString("operand", operand);
                p.setString("auxiliaryName", kBinding).setInt("auxiliaryPlane", 1);
                if (isTranscendental(operation)) {
                    p.setString("outputType", "Float32");
                }
                const ts::Image whole = runOver(p, 64, &raster, type);
                EXPECT_TRUE(whole.planes == runOver(p, 8, &raster, type).planes);
                EXPECT_TRUE(whole.planes == runOver(p, 16, &raster, type).planes);
            }
        }
    }
}
