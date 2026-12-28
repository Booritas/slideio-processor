// Requirements: UR-ALG-9
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include "core/detail/diagnostics.hpp"

#include <slideio/processor/core/error.hpp>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

struct Bound {
    bool set = false;
    double value = 0.0;
    bool exclusive = false;
};

} // namespace

class ParameterDescriptor::Impl {
public:
    std::string name;
    ParameterType type = ParameterType::Int;
    std::string description;
    std::string unit;
    bool required = false;
    std::string defaultJson; ///< Empty when there is no default; JSON text is never empty.
    double numericDefault = 0.0; ///< The default of an Int or Double parameter, for the range check.
    Bound lower;
    Bound upper;
    std::vector<std::string> spellings;
};

namespace {

std::string prefix(const char* method, const std::string& name) {
    return std::string("ParameterDescriptor::") + method + ": parameter '" + name + "'";
}

[[noreturn]] void refuse(const char* method, const std::string& name, const std::string& why) {
    throw InvalidArgumentError((prefix(method, name) + " " + why).c_str());
}

std::string numberText(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%g", value);
    return text;
}

void requireFinite(double value, const char* method, const std::string& name) {
    if (!std::isfinite(value)) {
        refuse(method, name, "is given a value that is not finite; JSON cannot hold it");
    }
}

void requireInside(double value, const Bound& lower, const Bound& upper, const char* method,
                   const std::string& name) {
    const std::string start = "default " + numberText(value);
    if (lower.set && (value < lower.value || (lower.exclusive && value == lower.value))) {
        refuse(method, name,
               start + (lower.exclusive ? " is not above its exclusive minimum" : " is below its minimum"));
    }
    if (upper.set && (value > upper.value || (upper.exclusive && value == upper.value))) {
        refuse(method, name,
               start + (upper.exclusive ? " is not below its exclusive maximum" : " is above its maximum"));
    }
}

template <typename Impl>
Impl& writable(const std::unique_ptr<Impl>& impl, const char* method) {
    if (!impl) {
        throw InvalidArgumentError((std::string("ParameterDescriptor::") + method +
                                    ": the descriptor was moved from").c_str());
    }
    return *impl;
}

/// The state a default setter may write: not required, and of an accepting type.
template <typename Impl>
Impl& forDefault(const std::unique_ptr<Impl>& impl, const char* method, bool (*accepts)(ParameterType)) {
    Impl& state = writable(impl, method);
    if (state.required) {
        refuse(method, state.name, "is required, so it takes no default");
    }
    if (!accepts(state.type)) {
        refuse(method, state.name, "is of another type than this default");
    }
    return state;
}

template <typename Write>
std::string jsonText(Write write, const char* what) {
    try {
        rapidjson::StringBuffer sb;
        JsonWriter writer(sb);
        write(writer);
        return std::string(sb.GetString(), sb.GetSize());
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        throw InternalError(what, context);
    }
}

void writeString(JsonWriter& writer, const std::string& text) {
    writer.String(text.c_str(), static_cast<rapidjson::SizeType>(text.size()));
}

/// The JSON Schema type of a parameter type.
const char* schemaType(ParameterType type) {
    switch (type) {
    case ParameterType::Int:
        return "integer";
    case ParameterType::Double:
        return "number";
    case ParameterType::Bool:
        return "boolean";
    case ParameterType::DoubleArray:
    case ParameterType::StringArray:
        return "array";
    case ParameterType::String:
    case ParameterType::Enum:
    case ParameterType::MeasurementSelection:
    case ParameterType::LayerBinding:
    case ParameterType::RasterBinding:
        break;
    }
    return "string";
}

/// The "x-kind" of a type whose string names something, or null.
const char* bindingKind(ParameterType type) {
    switch (type) {
    case ParameterType::MeasurementSelection:
        return "measurementSelection";
    case ParameterType::LayerBinding:
        return "layerBinding";
    case ParameterType::RasterBinding:
        return "rasterBinding";
    default:
        return nullptr;
    }
}

void writeBound(JsonWriter& writer, ParameterType type, const Bound& bound, const char* key,
                const char* exclusiveKey) {
    if (!bound.set) {
        return;
    }
    writer.Key(bound.exclusive ? exclusiveKey : key);
    // 2^63: the first magnitude an int64 cannot hold.
    if (type == ParameterType::Int && std::trunc(bound.value) == bound.value &&
        std::fabs(bound.value) < 9223372036854775808.0) {
        writer.Int64(static_cast<int64_t>(bound.value));
    } else {
        writer.Double(bound.value);
    }
}

} // namespace

ParameterDescriptor::ParameterDescriptor(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

ParameterDescriptor::ParameterDescriptor(const ParameterDescriptor& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

ParameterDescriptor::ParameterDescriptor(ParameterDescriptor&& other) noexcept = default;

ParameterDescriptor& ParameterDescriptor::operator=(const ParameterDescriptor& other) {
    if (this != &other) {
        auto copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

ParameterDescriptor& ParameterDescriptor::operator=(ParameterDescriptor&& other) noexcept = default;

ParameterDescriptor::~ParameterDescriptor() = default;

namespace {

template <typename Impl>
std::unique_ptr<Impl> declare(const char* name, ParameterType type, const char* factory) {
    if (name == nullptr || name[0] == '\0') {
        throw InvalidArgumentError((std::string("ParameterDescriptor::") + factory +
                                    ": the name must be non-null and non-empty").c_str());
    }
    auto impl = std::make_unique<Impl>();
    impl->name = name;
    impl->type = type;
    return impl;
}

} // namespace

ParameterDescriptor ParameterDescriptor::integer(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::Int, "integer"));
}

ParameterDescriptor ParameterDescriptor::real(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::Double, "real"));
}

ParameterDescriptor ParameterDescriptor::boolean(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::Bool, "boolean"));
}

ParameterDescriptor ParameterDescriptor::text(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::String, "text"));
}

ParameterDescriptor ParameterDescriptor::enumeration(const char* name, const char* const* spellings, int32_t count) {
    auto impl = declare<Impl>(name, ParameterType::Enum, "enumeration");
    if (spellings == nullptr || count < 1) {
        refuse("enumeration", impl->name, "has no spellings");
    }
    for (int32_t i = 0; i < count; ++i) {
        if (spellings[i] == nullptr) {
            refuse("enumeration", impl->name, "has a null spelling");
        }
        impl->spellings.emplace_back(spellings[i]);
    }
    return ParameterDescriptor(std::move(impl));
}

ParameterDescriptor ParameterDescriptor::realArray(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::DoubleArray, "realArray"));
}

ParameterDescriptor ParameterDescriptor::stringArray(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::StringArray, "stringArray"));
}

ParameterDescriptor ParameterDescriptor::measurementSelection(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::MeasurementSelection, "measurementSelection"));
}

ParameterDescriptor ParameterDescriptor::layerBinding(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::LayerBinding, "layerBinding"));
}

ParameterDescriptor ParameterDescriptor::rasterBinding(const char* name) {
    return ParameterDescriptor(declare<Impl>(name, ParameterType::RasterBinding, "rasterBinding"));
}

ParameterDescriptor& ParameterDescriptor::description(const char* text) {
    writable(impl_, "description").description = text != nullptr ? text : "";
    return *this;
}

ParameterDescriptor& ParameterDescriptor::unit(const char* unit) {
    writable(impl_, "unit").unit = unit != nullptr ? unit : "";
    return *this;
}

ParameterDescriptor& ParameterDescriptor::required() {
    Impl& state = writable(impl_, "required");
    if (!state.defaultJson.empty()) {
        refuse("required", state.name, "has a default, so it cannot be required");
    }
    state.required = true;
    return *this;
}

ParameterDescriptor& ParameterDescriptor::defaultInt(int64_t v) {
    Impl& state = forDefault(impl_, "defaultInt", [](ParameterType t) { return t == ParameterType::Int; });
    requireInside(static_cast<double>(v), state.lower, state.upper, "defaultInt", state.name);
    state.defaultJson = jsonText([v](JsonWriter& w) { w.Int64(v); },
                                 "ParameterDescriptor::defaultInt: serialisation failed");
    state.numericDefault = static_cast<double>(v);
    return *this;
}

ParameterDescriptor& ParameterDescriptor::defaultReal(double v) {
    Impl& state = forDefault(impl_, "defaultReal", [](ParameterType t) { return t == ParameterType::Double; });
    requireFinite(v, "defaultReal", state.name);
    requireInside(v, state.lower, state.upper, "defaultReal", state.name);
    state.defaultJson = jsonText([v](JsonWriter& w) { w.Double(v); },
                                 "ParameterDescriptor::defaultReal: serialisation failed");
    state.numericDefault = v;
    return *this;
}

ParameterDescriptor& ParameterDescriptor::defaultBool(bool v) {
    Impl& state = forDefault(impl_, "defaultBool", [](ParameterType t) { return t == ParameterType::Bool; });
    state.defaultJson = v ? "true" : "false";
    return *this;
}

ParameterDescriptor& ParameterDescriptor::defaultText(const char* v) {
    Impl& state = forDefault(impl_, "defaultText", [](ParameterType t) {
        return std::strcmp(schemaType(t), "string") == 0;
    });
    const std::string value = v != nullptr ? v : "";
    if (state.type == ParameterType::Enum &&
        std::find(state.spellings.begin(), state.spellings.end(), value) == state.spellings.end()) {
        refuse("defaultText", state.name, "default '" + value + "' is not among its spellings");
    }
    state.defaultJson = jsonText([&value](JsonWriter& w) { writeString(w, value); },
                                 "ParameterDescriptor::defaultText: serialisation failed");
    return *this;
}

ParameterDescriptor& ParameterDescriptor::defaultRealArray(const double* values, int32_t count) {
    Impl& state = forDefault(impl_, "defaultRealArray",
                             [](ParameterType t) { return t == ParameterType::DoubleArray; });
    if (count < 0 || (values == nullptr && count > 0)) {
        refuse("defaultRealArray", state.name, "has a negative count or a null array with a positive count");
    }
    for (int32_t i = 0; i < count; ++i) {
        requireFinite(values[i], "defaultRealArray", state.name);
    }
    state.defaultJson = jsonText(
        [values, count](JsonWriter& w) {
            w.StartArray();
            for (int32_t i = 0; i < count; ++i) {
                w.Double(values[i]);
            }
            w.EndArray();
        },
        "ParameterDescriptor::defaultRealArray: serialisation failed");
    return *this;
}

namespace {

template <typename Impl>
void setBound(Impl& state, Bound Impl::*side, double v, bool exclusive, const char* method) {
    if (state.type != ParameterType::Int && state.type != ParameterType::Double) {
        refuse(method, state.name, "is not numeric, so it takes no range");
    }
    requireFinite(v, method, state.name);
    const Bound bound{true, v, exclusive};
    if (!state.defaultJson.empty()) {
        requireInside(state.numericDefault, side == &Impl::lower ? bound : state.lower,
                      side == &Impl::upper ? bound : state.upper, method, state.name);
    }
    state.*side = bound;
}

} // namespace

ParameterDescriptor& ParameterDescriptor::minimum(double v, bool exclusive) {
    setBound(writable(impl_, "minimum"), &Impl::lower, v, exclusive, "minimum");
    return *this;
}

ParameterDescriptor& ParameterDescriptor::maximum(double v, bool exclusive) {
    setBound(writable(impl_, "maximum"), &Impl::upper, v, exclusive, "maximum");
    return *this;
}

const char* ParameterDescriptor::name() const noexcept {
    return impl_ ? impl_->name.c_str() : "";
}

ParameterType ParameterDescriptor::type() const noexcept {
    return impl_ ? impl_->type : ParameterType::Int;
}

const char* ParameterDescriptor::description() const noexcept {
    return impl_ ? impl_->description.c_str() : "";
}

const char* ParameterDescriptor::unit() const noexcept {
    return impl_ ? impl_->unit.c_str() : "";
}

bool ParameterDescriptor::isRequired() const noexcept {
    return impl_ && impl_->required;
}

bool ParameterDescriptor::hasDefault() const noexcept {
    return impl_ && !impl_->defaultJson.empty();
}

const char* ParameterDescriptor::defaultJson() const noexcept {
    return impl_ ? impl_->defaultJson.c_str() : "";
}

bool ParameterDescriptor::hasMinimum() const noexcept {
    return impl_ && impl_->lower.set;
}

double ParameterDescriptor::minimum() const noexcept {
    return impl_ ? impl_->lower.value : 0.0;
}

bool ParameterDescriptor::minimumExclusive() const noexcept {
    return impl_ && impl_->lower.exclusive;
}

bool ParameterDescriptor::hasMaximum() const noexcept {
    return impl_ && impl_->upper.set;
}

double ParameterDescriptor::maximum() const noexcept {
    return impl_ ? impl_->upper.value : 0.0;
}

bool ParameterDescriptor::maximumExclusive() const noexcept {
    return impl_ && impl_->upper.exclusive;
}

int32_t ParameterDescriptor::enumCount() const noexcept {
    return impl_ ? static_cast<int32_t>(impl_->spellings.size()) : 0;
}

const char* ParameterDescriptor::enumAt(int32_t index) const {
    if (index < 0 || index >= enumCount()) {
        throw InvalidArgumentError("ParameterDescriptor::enumAt: the index is out of range");
    }
    return impl_->spellings[static_cast<size_t>(index)].c_str();
}

int32_t ParameterDescriptor::toJson(char* buffer, int32_t capacity) const {
    const std::string json = jsonText(
        [this](JsonWriter& writer) {
            writer.StartObject();
            writer.Key("type");
            writer.String(schemaType(type()));
            if (type() == ParameterType::DoubleArray || type() == ParameterType::StringArray) {
                writer.Key("items");
                writer.StartObject();
                writer.Key("type");
                writer.String(type() == ParameterType::StringArray ? "string" : "number");
                writer.EndObject();
            }
            if (!impl_) {
                writer.EndObject();
                return;
            }
            if (!impl_->spellings.empty()) {
                writer.Key("enum");
                writer.StartArray();
                for (const std::string& spelling : impl_->spellings) {
                    writeString(writer, spelling);
                }
                writer.EndArray();
            }
            if (const char* kind = bindingKind(impl_->type)) {
                writer.Key("x-kind");
                writer.String(kind);
            }
            if (!impl_->defaultJson.empty()) {
                // RawValue takes the value's type only to place separators, the
                // same for every non-key value.
                writer.Key("default");
                writer.RawValue(impl_->defaultJson.data(), impl_->defaultJson.size(), rapidjson::kObjectType);
            }
            writeBound(writer, impl_->type, impl_->lower, "minimum", "exclusiveMinimum");
            writeBound(writer, impl_->type, impl_->upper, "maximum", "exclusiveMaximum");
            if (!impl_->description.empty()) {
                writer.Key("description");
                writeString(writer, impl_->description);
            }
            if (!impl_->unit.empty()) {
                writer.Key("x-unit");
                writeString(writer, impl_->unit);
            }
            writer.EndObject();
        },
        "ParameterDescriptor::toJson: serialisation failed");
    const int32_t length = static_cast<int32_t>(json.size());
    if (buffer != nullptr && capacity > 0) {
        const int32_t n = length < capacity - 1 ? length : capacity - 1;
        std::memcpy(buffer, json.data(), static_cast<size_t>(n));
        buffer[n] = '\0';
    }
    return length;
}

} // namespace slideio::processor
