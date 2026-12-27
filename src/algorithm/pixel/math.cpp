// Requirements: UR-PIX-10, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/sample_codec.hpp"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.math";
constexpr int64_t kMaximumPlane = std::numeric_limits<int32_t>::max();

enum class MathOperation : int32_t {
    Add,
    Subtract,
    Multiply,
    Divide,
    Minimum,
    Maximum,
    Invert,
    Log,
    Exp,
    Abs,
    Clip,
    Scale
};
constexpr const char* const kOperationSpellings[] = {"Add",    "Subtract", "Multiply", "Divide", "Minimum", "Maximum",
                                                     "Invert", "Log",      "Exp",      "Abs",    "Clip",    "Scale"};
constexpr int32_t kOperationCount = 12;

enum class OperandSource : int32_t { Constant, Plane, Auxiliary };
constexpr const char* const kOperandSpellings[] = {"Constant", "Plane", "Auxiliary"};
constexpr int32_t kOperandCount = 3;

enum class MathOutput : int32_t { Same, Float32, Float64 };
constexpr const char* const kOutputSpellings[] = {"Same", "Float32", "Float64"};
constexpr int32_t kOutputCount = 3;

struct MathParameters {
    MathOperation operation = MathOperation::Add;
    OperandSource operand = OperandSource::Constant;
    double constant = 0.0;
    double constant2 = 0.0;
    int32_t plane = 0;
    std::string auxiliaryName;
    int32_t auxiliaryPlane = 0;
    MathOutput outputType = MathOutput::Same;
};

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

bool isBinary(MathOperation operation) { return operation <= MathOperation::Maximum; }

std::string planesText(int32_t count) { return std::to_string(count) + (count == 1 ? " plane" : " planes"); }

// The operations on a sample x and an operand o, in double; the unary ones
// ignore o. NaN in x or o gives NaN, a division by zero apart.
struct Add {
    double operator()(double x, double o) const { return x + o; }
};
struct Subtract {
    double operator()(double x, double o) const { return x - o; }
};
struct Multiply {
    double operator()(double x, double o) const { return x * o; }
};
struct Divide {
    double operator()(double x, double o) const { return o == 0.0 ? 0.0 : x / o; }
};
struct Minimum {
    double operator()(double x, double o) const { return x < o || std::isnan(x) ? x : o; }
};
struct Maximum {
    double operator()(double x, double o) const { return x > o || std::isnan(x) ? x : o; }
};
struct Invert {
    double top;
    double operator()(double x, double) const { return top - x; }
};
struct Log {
    double operator()(double x, double) const { return std::log(x < DBL_MIN ? DBL_MIN : x); }
};
struct Exp {
    double operator()(double x, double) const { return std::exp(x); }
};
struct Abs {
    double operator()(double x, double) const { return std::fabs(x); }
};
struct Clip {
    double low;
    double high;
    double operator()(double x, double) const { return x < low ? low : x > high ? high : x; }
};
struct Scale {
    double gain;
    double offset;
    double operator()(double x, double) const { return x * gain + offset; }
};

// The C++ type of a sample; Half stands for Float16, which has none.
struct Half {};

template <typename T>
constexpr bool kConvertsExactly = std::is_floating_point<T>::value || (std::is_integral<T>::value && sizeof(T) < 8);

// The sample at column x as a double, a 64-bit integer rounded to the nearest.
template <typename T>
double load(const unsigned char* row, int64_t x, DataType type) {
    if constexpr (kConvertsExactly<T>) {
        T value;
        std::memcpy(&value, row + x * static_cast<int64_t>(sizeof(T)), sizeof(T));
        return static_cast<double>(value);
    } else {
        return detail::sampleAsDouble(detail::readSample(row, x, type));
    }
}

// Writes v at column x: into an integral type rounded half away from zero and
// saturated, NaN as 0; into a floating type the nearest value, a finite one
// beyond the type's range as its largest finite value.
template <typename T>
void store(unsigned char* row, int64_t x, DataType type, double v) {
    if constexpr (std::is_same<T, double>::value) {
        std::memcpy(row + x * static_cast<int64_t>(sizeof(T)), &v, sizeof(T));
    } else {
        if constexpr (std::is_integral<T>::value) {
            v = std::round(v);
        }
        bool overflowed = false;
        detail::writeSample(row, x, type, detail::Sample{detail::Sample::Kind::Float, 0, 0, v}, RoundingMode::Nearest,
                            OverflowMode::Saturate, overflowed);
    }
}

// The operand of one tile: a plane, or without one the constant.
struct Operand {
    const unsigned char* data = nullptr;
    int64_t strideBytes = 0;
    DataType type = DataType::Unknown;
    double constant = 0.0;
};

// One plane's work: `width` x `height` samples of the tile, which starts at
// `offset` within the input and the operand plane.
struct PlaneJob {
    const unsigned char* in;
    int64_t inStrideBytes;
    DataType inType;
    unsigned char* out;
    int64_t outStrideBytes;
    DataType outType;
    int64_t width;
    int64_t height;
    Point64 offset;
    Operand operand;
};

template <typename In, typename Out, typename Function>
void evaluate(const PlaneJob& job, Function function) {
    for (int64_t y = 0; y < job.height; ++y) {
        const unsigned char* inRow = job.in + (y + job.offset.y) * job.inStrideBytes;
        const unsigned char* operandRow =
            job.operand.data == nullptr ? nullptr : job.operand.data + (y + job.offset.y) * job.operand.strideBytes;
        unsigned char* outRow = job.out + y * job.outStrideBytes;
        double operand = job.operand.constant;
        for (int64_t x = 0; x < job.width; ++x) {
            const double sample = load<In>(inRow, x + job.offset.x, job.inType);
            if (operandRow != nullptr) {
                operand = detail::sampleAsDouble(detail::readSample(operandRow, x + job.offset.x, job.operand.type));
            }
            double result = function(sample, operand);
            // Finite values give a finite result, saturated as one beyond the
            // output type's range is.
            if (std::isinf(result) && std::isfinite(sample) && std::isfinite(operand)) {
                result = std::copysign(DBL_MAX, result);
            }
            store<Out>(outRow, x, job.outType, result);
        }
    }
}

template <typename In, typename Function>
void selectOutput(const PlaneJob& job, Function function) {
    if (job.outType == job.inType) {
        evaluate<In, In>(job, function);
    } else if (job.outType == DataType::Float32) {
        evaluate<In, float>(job, function);
    } else {
        evaluate<In, double>(job, function);
    }
}

template <typename Function>
void selectInput(const PlaneJob& job, Function function) {
    switch (job.inType) {
    case DataType::Byte: selectOutput<uint8_t>(job, function); return;
    case DataType::Int8: selectOutput<int8_t>(job, function); return;
    case DataType::UInt16: selectOutput<uint16_t>(job, function); return;
    case DataType::Int16: selectOutput<int16_t>(job, function); return;
    case DataType::UInt32: selectOutput<uint32_t>(job, function); return;
    case DataType::Int32: selectOutput<int32_t>(job, function); return;
    case DataType::UInt64: selectOutput<uint64_t>(job, function); return;
    case DataType::Int64: selectOutput<int64_t>(job, function); return;
    case DataType::Float16: selectOutput<Half>(job, function); return;
    case DataType::Float32: selectOutput<float>(job, function); return;
    case DataType::Float64: selectOutput<double>(job, function); return;
    default: internal("an input plane has no sample type");
    }
}

// What Invert subtracts a sample from: an integral type's maximum (a 64-bit
// one's as the nearest double), 1 for a floating type.
double inversionTop(DataType type) {
    if (dataTypeIsFloat(type)) {
        return 1.0;
    }
    const int bits = dataTypeSizeBytes(type) * 8 - (dataTypeIsSigned(type) ? 1 : 0);
    return std::ldexp(1.0, bits) - 1.0;
}

class MathOperationImpl : public Operation {
public:
    explicit MathOperationImpl(MathParameters settings) : settings_(std::move(settings)) {
        if (isBinary(settings_.operation) && settings_.operand == OperandSource::Auxiliary &&
            settings_.auxiliaryName.empty()) {
            fail("parameter 'auxiliaryName' must not be empty when parameter 'operand' is Auxiliary");
        }
        if (settings_.operation == MathOperation::Clip && settings_.constant2 < settings_.constant) {
            fail("parameter 'constant2', the upper bound of Clip, must not be below parameter 'constant', the lower");
        }
        parameters_.setString("operation", operationSpelling())
            .setString("operand", kOperandSpellings[static_cast<int32_t>(settings_.operand)])
            .setDouble("constant", settings_.constant)
            .setDouble("constant2", settings_.constant2)
            .setInt("plane", settings_.plane)
            .setString("auxiliaryName", settings_.auxiliaryName.c_str())
            .setInt("auxiliaryPlane", settings_.auxiliaryPlane)
            .setString("outputType", kOutputSpellings[static_cast<int32_t>(settings_.outputType)]);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // A Joint operation's output planes share one type, so Same needs the
    // input's planes to share theirs.
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType input) const override {
        switch (settings_.outputType) {
        case MathOutput::Float32: return DataType::Float32;
        case MathOutput::Float64: return DataType::Float64;
        case MathOutput::Same:
        default: return input;
        }
    }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override { return inputPlaneCount; }
    const OperationParameters& parameters() const override { return parameters_; }
    // None: each sample is computed in place and written straight to the output.
    int64_t workingSetBytesPerLevelPixel() const override { return 0; }
    int64_t workingSetBytesPerTile() const override { return 0; }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        if (out.planeCount() != in.planeCount()) {
            internal("the output has " + planesText(out.planeCount()) + " for " + std::to_string(in.planeCount()) +
                     " input planes");
        }
        // Every plane is checked before a sample is written.
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            const DataType type = in.planeType(p);
            if (needsFloatingOutput() && !dataTypeIsFloat(outputType(type))) {
                fail(std::string("operation '") + operationSpelling() +
                     "' needs a floating outputType for an integral input (plane type " + dataTypeName(type) + ")");
            }
            if (out.planeType(p) != outputType(type)) {
                internal("output plane " + std::to_string(p) + " is not of the declared type");
            }
        }
        const Operand operand = operandOf(context);
        const Point64 offset{context.tileRectAtLevel().x - context.haloRectAtLevel().x,
                             context.tileRectAtLevel().y - context.haloRectAtLevel().y};
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            applyPlane(PlaneJob{static_cast<const unsigned char*>(in.planeData(p)), in.planeRowStrideBytes(p),
                                in.planeType(p), static_cast<unsigned char*>(out.planeData(p)),
                                out.planeRowStrideBytes(p), out.planeType(p), out.width(), out.height(), offset,
                                operand});
        }
    }

private:
    const char* operationSpelling() const { return kOperationSpellings[static_cast<int32_t>(settings_.operation)]; }

    bool needsFloatingOutput() const {
        return settings_.operation == MathOperation::Log || settings_.operation == MathOperation::Exp;
    }

    // The operand every plane of the tile is combined with; a unary operation
    // looks at no plane and no binding.
    Operand operandOf(const OperationContext& context) const {
        if (!isBinary(settings_.operation) || settings_.operand == OperandSource::Constant) {
            Operand operand;
            operand.constant = settings_.constant;
            return operand;
        }
        if (settings_.operand == OperandSource::Plane) {
            const BlockView& in = context.input();
            if (settings_.plane >= in.planeCount()) {
                fail("the input has " + planesText(in.planeCount()) + ", plane " + std::to_string(settings_.plane) +
                     " is out of range");
            }
            return planeOperand(in, settings_.plane);
        }
        const BlockView* raster = context.auxiliary(settings_.auxiliaryName.c_str());
        if (raster == nullptr) {
            fail("binding '" + settings_.auxiliaryName + "' is not bound");
        }
        if (settings_.auxiliaryPlane >= raster->planeCount()) {
            fail("binding '" + settings_.auxiliaryName + "' has " + planesText(raster->planeCount()) +
                 ", auxiliaryPlane " + std::to_string(settings_.auxiliaryPlane) + " is out of range");
        }
        const Rect64 halo = context.haloRectAtLevel();
        if (raster->width() != halo.width || raster->height() != halo.height) {
            internal("the raster bound under '" + settings_.auxiliaryName + "' does not cover the halo rect");
        }
        return planeOperand(*raster, settings_.auxiliaryPlane);
    }

    static Operand planeOperand(const BlockView& view, int32_t plane) {
        Operand operand;
        operand.data = static_cast<const unsigned char*>(view.planeData(plane));
        operand.strideBytes = view.planeRowStrideBytes(plane);
        operand.type = view.planeType(plane);
        return operand;
    }

    void applyPlane(const PlaneJob& job) const {
        switch (settings_.operation) {
        case MathOperation::Add: selectInput(job, Add{}); return;
        case MathOperation::Subtract: selectInput(job, Subtract{}); return;
        case MathOperation::Multiply: selectInput(job, Multiply{}); return;
        case MathOperation::Divide: selectInput(job, Divide{}); return;
        case MathOperation::Minimum: selectInput(job, Minimum{}); return;
        case MathOperation::Maximum: selectInput(job, Maximum{}); return;
        case MathOperation::Invert: selectInput(job, Invert{inversionTop(job.inType)}); return;
        case MathOperation::Log: selectInput(job, Log{}); return;
        case MathOperation::Exp: selectInput(job, Exp{}); return;
        case MathOperation::Abs: selectInput(job, Abs{}); return;
        case MathOperation::Clip: selectInput(job, Clip{settings_.constant, settings_.constant2}); return;
        case MathOperation::Scale: selectInput(job, Scale{settings_.constant, settings_.constant2}); return;
        }
    }

    MathParameters settings_;
    OperationParameters parameters_;
};

int32_t readPlane(detail::BagReader& bag, const char* key) {
    const int64_t plane = bag.getInt(key, 0);
    if (plane < 0 || plane > kMaximumPlane) {
        bag.throwBadValue(key, "must be from 0 to 2147483647");
    }
    return static_cast<int32_t>(plane);
}

OperationPtr mathFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    if (!bag.contains("operation")) {
        bag.throwBadValue("operation", "is required");
    }
    MathParameters settings;
    settings.operation = bag.getEnum("operation", MathOperation::Add, kOperationSpellings, kOperationCount);
    settings.operand = bag.getEnum("operand", OperandSource::Constant, kOperandSpellings, kOperandCount);
    settings.constant = bag.getDouble("constant", 0.0);
    settings.constant2 = bag.getDouble("constant2", 0.0);
    settings.plane = readPlane(bag, "plane");
    settings.auxiliaryName = bag.getString("auxiliaryName", "");
    settings.auxiliaryPlane = readPlane(bag, "auxiliaryPlane");
    settings.outputType = bag.getEnum("outputType", MathOutput::Same, kOutputSpellings, kOutputCount);
    bag.finish();
    return std::make_shared<MathOperationImpl>(std::move(settings));
}

} // namespace

namespace detail {

OperationFactoryPtr makeMathFactory() {
    // The default bag names no operation, which the parser refuses; the
    // declarations are those of the defaults with one filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Combines every plane, sample by sample, with a constant, a plane or a bound raster.",
            {ParameterDescriptor::enumeration("operation", kOperationSpellings, kOperationCount)
                 .required()
                 .description("What is computed. Add, Subtract, Multiply, Divide, Minimum and Maximum combine a "
                              "sample with the operand; the others use the sample alone. Divide by zero gives 0. "
                              "Invert is the input type's maximum minus the sample, or 1 minus it for a floating "
                              "type. Log and Exp are natural and need a floating outputType for an integral input; "
                              "Log raises a sample to the smallest positive normal double first"),
             ParameterDescriptor::enumeration("operand", kOperandSpellings, kOperandCount)
                 .defaultText("Constant")
                 .description("Where the operand of a two-operand operation comes from. Constant: the value of "
                              "constant; Plane: the input plane named by plane; Auxiliary: the raster named by "
                              "auxiliaryName and auxiliaryPlane. Ignored by Invert, Log, Exp, Abs, Clip and Scale"),
             ParameterDescriptor::real("constant")
                 .defaultReal(0.0)
                 .description("The operand when operand is Constant; for Clip the lower bound, for Scale the "
                              "multiplier"),
             ParameterDescriptor::real("constant2")
                 .defaultReal(0.0)
                 .description("For Clip the upper bound, not below constant; for Scale the offset added after "
                              "multiplying; not used by the other operations"),
             ParameterDescriptor::integer("plane")
                 .defaultInt(0)
                 .minimum(0)
                 .maximum(static_cast<double>(kMaximumPlane))
                 .description("The input plane every plane is combined with, counted from 0; used only when operand "
                              "is Plane"),
             ParameterDescriptor::rasterBinding("auxiliaryName")
                 .defaultText("")
                 .description("The raster every plane is combined with; used only when operand is Auxiliary, and "
                              "then not empty"),
             ParameterDescriptor::integer("auxiliaryPlane")
                 .defaultInt(0)
                 .minimum(0)
                 .maximum(static_cast<double>(kMaximumPlane))
                 .description("The plane of the raster, counted from 0; used only when operand is Auxiliary"),
             ParameterDescriptor::enumeration("outputType", kOutputSpellings, kOutputCount)
                 .defaultText("Same")
                 .description("The data type of the output; Same: the input's. An integral output is rounded half "
                              "away from zero and saturated")}},
        &mathFromParameters, std::make_shared<MathOperationImpl>(MathParameters()),
        "Analytic: per-pixel double arithmetic", "O(n) in the samples");
}

} // namespace detail

} // namespace slideio::processor
