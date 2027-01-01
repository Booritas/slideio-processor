// Requirements: UR-IMG-12, UR-ALG-4, UR-ALG-6, UR-ALG-8, UR-ALG-9, UR-EXT-5, UR-STG-14
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include "core/detail/diagnostics.hpp"

#include <slideio/processor/core/error.hpp>

#include <pipeline/detail/type_contract.hpp>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

bool isNullOrEmpty(const char* text) {
    return text == nullptr || text[0] == '\0';
}

bool sameText(const char* a, const char* b) {
    return a != nullptr && b != nullptr && std::strcmp(a, b) == 0;
}

// What the name of every object rule starts with.
constexpr char kRulePrefix[] = "object.";

// The columns of the support matrix, in the order of DataType.
constexpr DataType kMatrixTypes[] = {DataType::Byte,    DataType::Int8,    DataType::UInt16,  DataType::Int16,
                                     DataType::UInt32,  DataType::Int32,   DataType::UInt64,  DataType::Int64,
                                     DataType::Float16, DataType::Float32, DataType::Float64};

using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

void writeText(JsonWriter& writer, const char* key, const char* text) {
    writer.Key(key);
    writer.String(text != nullptr ? text : "");
}

// The factory's outputPlaneCount(), or nothing when it refuses that many input planes.
std::optional<int32_t> planesFor(const OperationFactory& factory, int32_t inputPlaneCount) {
    try {
        return factory.outputPlaneCount(inputPlaneCount);
    } catch (const ProcessorError&) {
        return std::nullopt;
    }
}

void writeOutputPlaneCount(JsonWriter& writer, const OperationFactory& factory) {
    const std::optional<int32_t> one = planesFor(factory, 1);
    const std::optional<int32_t> three = planesFor(factory, 3);
    writer.Key("outputPlaneCount");
    if (one == 1 && three == 3) {
        writer.String("perInputPlane");
    } else if (one || three) {
        writer.Int(one ? *one : *three);
    } else {
        writer.Null();
    }
}

// Factory is OperationFactory or ObjectRuleFactory.
template <typename Factory>
void writeParameters(JsonWriter& writer, const Factory& factory) {
    // One visit, so both members below describe the same set of declarations.
    std::vector<const ParameterDescriptor*> parameters;
    factory.forEachParameter(
        [](const ParameterDescriptor& parameter, void* context) {
            static_cast<std::vector<const ParameterDescriptor*>*>(context)->push_back(&parameter);
        },
        &parameters);
    writer.Key("parameters");
    writer.StartObject();
    writeText(writer, "$schema", "https://json-schema.org/draft/2020-12/schema");
    writeText(writer, "type", "object");
    writer.Key("properties");
    writer.StartObject();
    for (const ParameterDescriptor* parameter : parameters) {
        const int32_t length = parameter->toJson(nullptr, 0);
        std::string property(static_cast<size_t>(length) + 1, '\0');
        parameter->toJson(property.data(), length + 1);
        writer.Key(parameter->name());
        writer.RawValue(property.data(), static_cast<size_t>(length), rapidjson::kObjectType);
    }
    writer.EndObject();
    writer.Key("required");
    writer.StartArray();
    for (const ParameterDescriptor* parameter : parameters) {
        if (parameter->isRequired()) {
            writer.String(parameter->name());
        }
    }
    writer.EndArray();
    writer.Key("additionalProperties");
    writer.Bool(false);
    writer.EndObject();
}

void writeDescription(JsonWriter& writer, const std::string& name, const OperationFactory& factory) {
    writer.StartObject();
    writeText(writer, "name", name.c_str());
    writeText(writer, "kind", "operation");
    writeText(writer, "description", factory.description());
    writeText(writer, "arity", factory.arity() == ChannelArity::Joint ? "Joint" : "PerChannel");
    writer.Key("supportedTypes");
    writer.StartArray();
    const DataTypeSet types = factory.supportedTypes();
    for (const DataType type : kMatrixTypes) {
        if (types.contains(type)) {
            writer.String(dataTypeName(type));
        }
    }
    writer.EndArray();
    writer.Key("requiresUniformTypes");
    writer.Bool(factory.requiresUniformTypes());
    const Halo halo = factory.halo();
    writer.Key("halo");
    writer.StartObject();
    writer.Key("x");
    writer.Int(std::max(halo.left, halo.right));
    writer.Key("y");
    writer.Int(std::max(halo.top, halo.bottom));
    writer.EndObject();
    writer.Key("producesObjects");
    writer.Bool(factory.producesObjects());
    writer.Key("isDeterministic");
    writer.Bool(factory.isDeterministic());
    writeText(writer, "origin", factory.origin());
    writeText(writer, "correctnessReference", factory.correctnessReference());
    writeText(writer, "complexityNote", factory.complexityNote());
    writeOutputPlaneCount(writer, factory);
    writeText(writer, "figuresFor", "defaults");
    writeParameters(writer, factory);
    writer.EndObject();
}

void writeWrittenRaster(JsonWriter& writer, const ObjectRuleFactory& factory) {
    writer.Key("writesRaster");
    DataType type = DataType::Unknown;
    int32_t planeCount = 0;
    if (!factory.writtenRasterFormat(type, planeCount)) {
        writer.Null();
        return;
    }
    writer.StartObject();
    writeText(writer, "type", dataTypeName(type));
    writer.Key("planes");
    writer.Int(planeCount);
    writer.EndObject();
}

// Why `name`, which is no object rule, is refused as one.
std::string notARule(const char* name, bool isOperation) {
    const std::string quoted = std::string("'") + name + "'";
    return isOperation ? quoted + " is an operation, not an object rule"
                       : "no object rule named " + quoted + " is registered";
}

void writeRuleDescription(JsonWriter& writer, const std::string& name, const ObjectRuleFactory& factory) {
    writer.StartObject();
    writeText(writer, "name", name.c_str());
    writeText(writer, "kind", "objectRule");
    writeText(writer, "description", factory.description());
    writeText(writer, "correctnessReference", factory.correctnessReference());
    writeWrittenRaster(writer, factory);
    writeText(writer, "figuresFor", "defaults");
    writeParameters(writer, factory);
    writer.EndObject();
}

// Calls a factory's create(). What it throws beyond ProcessorError and
// std::bad_alloc becomes an InternalError; @p label starts its message.
template <typename Factory>
auto createFrom(const Factory& factory, const OperationParameters& parameters, const char* name,
                const std::string& label) {
    try {
        return factory.create(parameters);
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        context.operationName = name;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        throw InternalError((label + " failed in its factory").c_str(), context);
    } catch (...) {
        ErrorContext context;
        context.operationName = name;
        context.cause = "an exception not derived from std::exception";
        throw InternalError((label + " failed in its factory").c_str(), context);
    }
}

// Runs @p write over a JSON writer and copies the text to the caller's buffer
// as OperationParameters::toJson() does.
template <typename Write>
int32_t fillJson(char* buffer, int32_t capacity, const char* caller, Write write) {
    rapidjson::StringBuffer json;
    try {
        JsonWriter writer(json);
        write(writer);
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        throw InternalError((std::string(caller) + ": a factory failed").c_str(), context);
    } catch (...) {
        ErrorContext context;
        context.cause = "an exception not derived from std::exception";
        throw InternalError((std::string(caller) + ": a factory failed").c_str(), context);
    }
    const int32_t length = static_cast<int32_t>(json.GetSize());
    if (buffer != nullptr && capacity > 0) {
        const int32_t n = std::min(length, capacity - 1);
        std::memcpy(buffer, json.GetString(), static_cast<size_t>(n));
        buffer[n] = '\0';
    }
    return length;
}

} // namespace

OperationFactory::~OperationFactory() = default;

TileRequirement OperationFactory::tileRequirement() const {
    return TileRequirement::Halo;
}

int64_t OperationFactory::workingSetBytesPerLevelPixel() const {
    return 0;
}

bool OperationFactory::producesObjects() const {
    return false;
}

bool OperationFactory::isDeterministic() const {
    return true;
}

const char* OperationFactory::origin() const {
    return "";
}

int32_t OperationFactory::outputPlaneCount(int32_t inputPlaneCount) const {
    return inputPlaneCount;
}

int64_t OperationFactory::workingSetBytesPerTile() const {
    return 0;
}

int64_t OperationFactory::accumulatedStateBytes(int32_t) const {
    return 0;
}

int64_t OperationFactory::accumulatedStateBytesOver(int64_t, int32_t) const {
    return 0;
}

const char* OperationFactory::description() const {
    return "";
}

int32_t OperationFactory::parameterCount() const {
    return 0;
}

const ParameterDescriptor& OperationFactory::parameterAt(int32_t) const {
    throw InvalidArgumentError("OperationFactory::parameterAt: index out of range");
}

void OperationFactory::forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const {
    const int32_t count = parameterCount();
    for (int32_t i = 0; i < count; ++i) {
        visit(parameterAt(i), context);
    }
}

// std::map keeps the names in ascending bytewise order (char compares as
// unsigned char) and never moves a node, so a name or a factory pointer handed
// out stays valid: nothing is ever removed. The transparent comparator finds a
// const char* without building a std::string, so lookups do not allocate.
class OperationCatalog::Impl {
public:
    OperationFactoryPtr find(const char* name, const char* caller) const {
        if (name == nullptr) {
            throw InvalidArgumentError((std::string(caller) + ": the operation name is null").c_str());
        }
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto it = factories.find(name);
        if (it == factories.end()) {
            const bool isRule = rules.find(name) != rules.end();
            lock.unlock();
            throw InvalidArgumentError(
                (isRule ? std::string(caller) + ": '" + name + "' is an object rule, not an operation"
                        : std::string(caller) + ": no operation named '" + name + "' is registered")
                    .c_str());
        }
        return it->second;
    }

    // The rule's factory, or null when the name is null or not a rule's.
    ObjectRuleFactoryPtr ruleOrNull(const char* name) const {
        if (name == nullptr) {
            return nullptr;
        }
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto it = rules.find(name);
        return it != rules.end() ? it->second : nullptr;
    }

    // Whether either map holds the name. The caller holds the lock.
    bool isTaken(const std::string& name) const { return factories.count(name) != 0 || rules.count(name) != 0; }

    mutable std::shared_mutex mutex;
    std::map<std::string, OperationFactoryPtr, std::less<>> factories;
    std::map<std::string, ObjectRuleFactoryPtr, std::less<>> rules; // no name is in both maps
};

OperationCatalog::OperationCatalog() : impl_(std::make_unique<Impl>()) {}

OperationCatalog::~OperationCatalog() = default;

OperationCatalog& OperationCatalog::instance() noexcept {
    static OperationCatalog catalog;
    return catalog;
}

void OperationCatalog::registerFactory(OperationFactoryPtr factory) {
    if (factory == nullptr) {
        throw InvalidArgumentError("OperationCatalog::registerFactory: the factory is null");
    }
    const char* name = factory->name();
    if (isNullOrEmpty(name)) {
        throw InvalidArgumentError("OperationCatalog::registerFactory: the factory's name is null or empty");
    }
    const std::string key = name;
    if (isNullOrEmpty(factory->correctnessReference())) {
        throw InvalidArgumentError(("OperationCatalog::registerFactory: operation '" + key +
                                    "' names no correctness reference (UR-ALG-6)")
                                       .c_str());
    }
    if (factory->complexityNote() == nullptr) {
        throw InvalidArgumentError(
            ("OperationCatalog::registerFactory: operation '" + key + "' has a null complexity note").c_str());
    }
    std::unique_lock<std::shared_mutex> lock(impl_->mutex);
    if (impl_->isTaken(key)) {
        const char* kind = impl_->rules.count(key) != 0 ? "object rule" : "operation";
        lock.unlock();
        throw InvalidArgumentError((std::string("OperationCatalog::registerFactory: an ") + kind + " named '" + key +
                                    "' is already registered")
                                       .c_str());
    }
    impl_->factories.emplace(key, std::move(factory));
}

bool OperationCatalog::isRegistered(const char* name) const noexcept {
    if (name == nullptr) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return impl_->factories.find(name) != impl_->factories.end();
}

OperationPtr OperationCatalog::create(const char* name, const OperationParameters& parameters) const {
    const OperationFactoryPtr factory = impl_->find(name, "OperationCatalog::create");
    const std::string label = std::string("OperationCatalog::create: operation '") + name + "'";

    OperationPtr operation = createFrom(*factory, parameters, name, label);
    if (operation == nullptr) {
        throw InternalError((label + ": the factory returned no operation").c_str());
    }

    const auto mismatch = [&label](const char* field) {
        return InternalError((label + ": " + field + " differs from its factory's").c_str());
    };
    if (!sameText(operation->name(), factory->name())) {
        throw mismatch("name");
    }
    if (operation->arity() != factory->arity()) {
        throw mismatch("arity");
    }
    if (operation->requiresUniformTypes() != factory->requiresUniformTypes()) {
        throw mismatch("requiresUniformTypes");
    }
    if (!(operation->supportedTypes() == factory->supportedTypes())) {
        throw mismatch("supportedTypes");
    }
    if (operation->producesObjects() != factory->producesObjects()) {
        throw mismatch("producesObjects");
    }
    return operation;
}

int32_t OperationCatalog::count() const noexcept {
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return static_cast<int32_t>(impl_->factories.size());
}

const char* OperationCatalog::nameAt(int32_t index) const {
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    if (index < 0 || static_cast<size_t>(index) >= impl_->factories.size()) {
        const size_t size = impl_->factories.size();
        lock.unlock();
        throw InvalidArgumentError(("OperationCatalog::nameAt: index " + std::to_string(index) +
                                    " is out of range for " + std::to_string(size) + " operations")
                                       .c_str());
    }
    return std::next(impl_->factories.begin(), index)->first.c_str();
}

ChannelArity OperationCatalog::arity(const char* name) const {
    return impl_->find(name, "OperationCatalog::arity")->arity();
}

DataTypeSet OperationCatalog::supportedTypes(const char* name) const {
    return impl_->find(name, "OperationCatalog::supportedTypes")->supportedTypes();
}

Halo OperationCatalog::halo(const char* name) const {
    return impl_->find(name, "OperationCatalog::halo")->halo();
}

const char* OperationCatalog::correctnessReference(const char* name) const {
    return impl_->find(name, "OperationCatalog::correctnessReference")->correctnessReference();
}

const char* OperationCatalog::complexityNote(const char* name) const {
    return impl_->find(name, "OperationCatalog::complexityNote")->complexityNote();
}

TileRequirement OperationCatalog::tileRequirement(const char* name) const {
    return impl_->find(name, "OperationCatalog::tileRequirement")->tileRequirement();
}

int64_t OperationCatalog::workingSetBytesPerLevelPixel(const char* name) const {
    return impl_->find(name, "OperationCatalog::workingSetBytesPerLevelPixel")->workingSetBytesPerLevelPixel();
}

bool OperationCatalog::producesObjects(const char* name) const {
    return impl_->find(name, "OperationCatalog::producesObjects")->producesObjects();
}

bool OperationCatalog::isDeterministic(const char* name) const {
    return impl_->find(name, "OperationCatalog::isDeterministic")->isDeterministic();
}

const char* OperationCatalog::origin(const char* name) const {
    return impl_->find(name, "OperationCatalog::origin")->origin();
}

int32_t OperationCatalog::outputPlaneCount(const char* name, int32_t inputPlaneCount) const {
    return impl_->find(name, "OperationCatalog::outputPlaneCount")->outputPlaneCount(inputPlaneCount);
}

int64_t OperationCatalog::workingSetBytesPerTile(const char* name) const {
    return impl_->find(name, "OperationCatalog::workingSetBytesPerTile")->workingSetBytesPerTile();
}

int64_t OperationCatalog::accumulatedStateBytes(const char* name, int32_t planeCount) const {
    return impl_->find(name, "OperationCatalog::accumulatedStateBytes")->accumulatedStateBytes(planeCount);
}

int64_t OperationCatalog::accumulatedStateBytesOver(const char* name, int64_t levelPixels, int32_t planeCount) const {
    return impl_->find(name, "OperationCatalog::accumulatedStateBytesOver")
        ->accumulatedStateBytesOver(levelPixels, planeCount);
}

const char* OperationCatalog::description(const char* name) const {
    return impl_->find(name, "OperationCatalog::description")->description();
}

int32_t OperationCatalog::parameterCount(const char* name) const {
    return impl_->find(name, "OperationCatalog::parameterCount")->parameterCount();
}

const ParameterDescriptor& OperationCatalog::parameterAt(const char* name, int32_t index) const {
    return impl_->find(name, "OperationCatalog::parameterAt")->parameterAt(index);
}

void OperationCatalog::forEachParameter(const char* name, void (*visit)(const ParameterDescriptor&, void*),
                                        void* context) const {
    if (const ObjectRuleFactoryPtr rule = impl_->ruleOrNull(name)) {
        rule->forEachParameter(visit, context);
        return;
    }
    impl_->find(name, "OperationCatalog::forEachParameter")->forEachParameter(visit, context);
}

int32_t OperationCatalog::describe(const char* name, char* buffer, int32_t capacity) const {
    if (const ObjectRuleFactoryPtr rule = impl_->ruleOrNull(name)) {
        return fillJson(buffer, capacity, "OperationCatalog::describe",
                        [&](JsonWriter& writer) { writeRuleDescription(writer, name, *rule); });
    }
    const OperationFactoryPtr factory = impl_->find(name, "OperationCatalog::describe");
    return fillJson(buffer, capacity, "OperationCatalog::describe",
                    [&](JsonWriter& writer) { writeDescription(writer, name, *factory); });
}

int32_t OperationCatalog::describeAll(char* buffer, int32_t capacity) const {
    // One consistent snapshot, read outside the lock: a factory may call the catalog.
    std::vector<std::pair<std::string, OperationFactoryPtr>> factories;
    std::vector<std::pair<std::string, ObjectRuleFactoryPtr>> rules;
    {
        std::shared_lock<std::shared_mutex> lock(impl_->mutex);
        factories.assign(impl_->factories.begin(), impl_->factories.end());
        rules.assign(impl_->rules.begin(), impl_->rules.end());
    }
    return fillJson(buffer, capacity, "OperationCatalog::describeAll", [&factories, &rules](JsonWriter& writer) {
        writer.StartArray();
        for (const auto& entry : factories) {
            writeDescription(writer, entry.first, *entry.second);
        }
        for (const auto& entry : rules) {
            writeRuleDescription(writer, entry.first, *entry.second);
        }
        writer.EndArray();
    });
}

void OperationCatalog::registerRuleFactory(ObjectRuleFactoryPtr factory) {
    if (factory == nullptr) {
        throw InvalidArgumentError("OperationCatalog::registerRuleFactory: the factory is null");
    }
    const char* name = factory->name();
    const std::string key = name != nullptr ? name : "";
    if (key.size() < sizeof(kRulePrefix) || key.rfind(kRulePrefix, 0) != 0) {
        throw InvalidArgumentError(("OperationCatalog::registerRuleFactory: the name '" + key +
                                    "' is not '" + kRulePrefix + "' followed by the rule's own name")
                                       .c_str());
    }
    if (isNullOrEmpty(factory->correctnessReference())) {
        throw InvalidArgumentError(("OperationCatalog::registerRuleFactory: object rule '" + key +
                                    "' names no correctness reference (UR-ALG-6)")
                                       .c_str());
    }
    std::unique_lock<std::shared_mutex> lock(impl_->mutex);
    if (impl_->isTaken(key)) {
        const char* kind = impl_->rules.count(key) != 0 ? "object rule" : "operation";
        lock.unlock();
        throw InvalidArgumentError((std::string("OperationCatalog::registerRuleFactory: an ") + kind + " named '" +
                                    key + "' is already registered")
                                       .c_str());
    }
    impl_->rules.emplace(key, std::move(factory));
}

bool OperationCatalog::isRule(const char* name) const noexcept {
    if (name == nullptr) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return impl_->rules.find(name) != impl_->rules.end();
}

ObjectRulePtr OperationCatalog::createRule(const char* name, const OperationParameters& parameters) const {
    if (name == nullptr) {
        throw InvalidArgumentError("OperationCatalog::createRule: the rule name is null");
    }
    const ObjectRuleFactoryPtr factory = impl_->ruleOrNull(name);
    if (factory == nullptr) {
        throw InvalidArgumentError(
            ("OperationCatalog::createRule: " + notARule(name, isRegistered(name))).c_str());
    }
    const std::string label = std::string("OperationCatalog::createRule: object rule '") + name + "'";
    ObjectRulePtr rule = createFrom(*factory, parameters, name, label);
    if (rule == nullptr) {
        throw InternalError((label + ": the factory returned no rule").c_str());
    }
    if (!sameText(rule->name(), factory->name())) {
        throw InternalError((label + ": name differs from its factory's").c_str());
    }
    return rule;
}

bool OperationCatalog::ruleWritesRaster(const char* name, DataType& type, int32_t& planeCount) const {
    if (name == nullptr) {
        throw InvalidArgumentError("OperationCatalog::ruleWritesRaster: the rule name is null");
    }
    const ObjectRuleFactoryPtr factory = impl_->ruleOrNull(name);
    if (factory == nullptr) {
        throw InvalidArgumentError(
            ("OperationCatalog::ruleWritesRaster: " + notARule(name, isRegistered(name))).c_str());
    }
    return factory->writtenRasterFormat(type, planeCount);
}

int32_t OperationCatalog::ruleCount() const noexcept {
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return static_cast<int32_t>(impl_->rules.size());
}

const char* OperationCatalog::ruleNameAt(int32_t index) const {
    std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    if (index < 0 || static_cast<size_t>(index) >= impl_->rules.size()) {
        const size_t size = impl_->rules.size();
        lock.unlock();
        throw InvalidArgumentError(("OperationCatalog::ruleNameAt: index " + std::to_string(index) +
                                    " is out of range for " + std::to_string(size) + " object rules")
                                       .c_str());
    }
    return std::next(impl_->rules.begin(), index)->first.c_str();
}

int64_t OperationCatalog::writeSupportMatrix(const char* path) const {
    if (isNullOrEmpty(path)) {
        throw InvalidArgumentError("OperationCatalog::writeSupportMatrix: the path is null or empty");
    }

    std::string text = "operation";
    for (const DataType type : kMatrixTypes) {
        text += ',';
        text += dataTypeName(type);
    }
    text += '\n';
    {
        // One consistent snapshot: the shared lock is held while the rows are read.
        std::shared_lock<std::shared_mutex> lock(impl_->mutex);
        for (const auto& entry : impl_->factories) {
            const DataTypeSet declared = entry.second->supportedTypes();
            text += entry.first;
            for (const DataType type : kMatrixTypes) {
                text += detail::operationAccepts(declared, type) ? ",yes" : ",no";
            }
            text += '\n';
        }
    }

    const std::string where = path;
    std::ofstream out(std::filesystem::u8path(where), std::ios::binary | std::ios::trunc);
    if (!out) {
        throw IoError(
            detail::withPath("OperationCatalog::writeSupportMatrix: cannot open the file for writing", where).c_str());
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) {
        throw IoError(detail::withPath("OperationCatalog::writeSupportMatrix: cannot write the file", where).c_str());
    }
    return static_cast<int64_t>(text.size());
}

} // namespace slideio::processor
