// Requirements: UR-IMG-12, UR-ALG-4, UR-ALG-6, UR-ALG-8, UR-ALG-9, UR-EXT-5
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/backend.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <pipeline/detail/type_contract.hpp>

#include <pipeline/public_only/third_party_operation.hpp>
#include <pipeline/test_support/operation_conformance.hpp>
#include <pipeline/test_support/test_operations.hpp>
#include <pipeline/test_support/test_rules.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using slideio::processor::ChannelArity;
using slideio::processor::DataType;
using slideio::processor::DataTypeSet;
using slideio::processor::Halo;
using slideio::processor::InternalError;
using slideio::processor::InvalidArgumentError;
using slideio::processor::IoError;
using slideio::processor::ObjectRulePtr;
using slideio::processor::Operation;
using slideio::processor::OperationCatalog;
using slideio::processor::OperationContext;
using slideio::processor::OperationFactory;
using slideio::processor::OperationFactoryPtr;
using slideio::processor::OperationParameters;
using slideio::processor::OperationPtr;
using slideio::processor::ParameterDescriptor;
using slideio::processor::TileRequirement;
namespace detail = slideio::processor::detail;
namespace ts = slideio::processor::testing_support;

namespace {

// What a StubFactory declares, and what the operation it creates declares when
// a test wants the two to disagree.
struct StubSpec {
    std::string name;
    ChannelArity arity = ChannelArity::PerChannel;
    DataTypeSet types = DataTypeSet().add(DataType::Byte);
    Halo halo = Halo::none();
    Halo operationHalo = Halo::none();
    DataTypeSet operationTypes = DataTypeSet().add(DataType::Byte);
    TileRequirement tileRequirement = TileRequirement::Halo;
    int64_t workingSet = 0;
    bool producesObjects = false;
    bool operationProducesObjects = false;
    const char* reference = "Analytic";
    const char* note = "O(n)";
    bool returnNull = false;
};

class StubOperation : public Operation {
public:
    explicit StubOperation(const StubSpec& spec) : spec_(spec) {}
    const char* name() const override { return spec_.name.c_str(); }
    ChannelArity arity() const override { return spec_.arity; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return spec_.operationTypes; }
    Halo halo() const override { return spec_.operationHalo; }
    DataType outputType(DataType type) const override { return type; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}
    TileRequirement tileRequirement() const override { return spec_.tileRequirement; }
    bool producesObjects() const override { return spec_.operationProducesObjects; }

private:
    StubSpec spec_;
    OperationParameters parameters_;
};

class StubFactory : public OperationFactory {
public:
    explicit StubFactory(StubSpec spec) : spec_(std::move(spec)) {}
    OperationPtr create(const OperationParameters&) const override {
        if (spec_.returnNull) {
            return nullptr;
        }
        return std::make_shared<StubOperation>(spec_);
    }
    const char* name() const override { return spec_.name.c_str(); }
    ChannelArity arity() const override { return spec_.arity; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return spec_.types; }
    Halo halo() const override { return spec_.halo; }
    const char* correctnessReference() const override { return spec_.reference; }
    const char* complexityNote() const override { return spec_.note; }
    TileRequirement tileRequirement() const override { return spec_.tileRequirement; }
    int64_t workingSetBytesPerLevelPixel() const override { return spec_.workingSet; }
    bool producesObjects() const override { return spec_.producesObjects; }
    int32_t outputPlaneCount(int32_t n) const override { return n + 1; }

protected:
    StubSpec spec_;
};

// A factory that declares WholeLevel while the operation it creates says Halo.
class LyingFactory : public StubFactory {
public:
    using StubFactory::StubFactory;
    TileRequirement tileRequirement() const override { return TileRequirement::WholeLevel; }
};

// A factory whose create() throws something: a std::exception, or an int.
class ThrowingFactory : public StubFactory {
public:
    ThrowingFactory(StubSpec spec, bool standard) : StubFactory(std::move(spec)), standard_(standard) {}
    OperationPtr create(const OperationParameters&) const override {
        if (standard_) {
            throw std::runtime_error("factory exploded");
        }
        throw 42;
    }

private:
    bool standard_;
};

StubSpec specNamed(const std::string& name) {
    StubSpec spec;
    spec.name = name;
    return spec;
}

OperationFactoryPtr stub(const StubSpec& spec) {
    return std::make_shared<StubFactory>(spec);
}

// The catalog is a process singleton and tests may repeat, so register once.
void registerOnce(const OperationFactoryPtr& factory) {
    if (!OperationCatalog::instance().isRegistered(factory->name())) {
        OperationCatalog::instance().registerFactory(factory);
    }
}

template <typename Fn>
std::string messageOf(Fn&& fn) {
    try {
        fn();
    } catch (const slideio::processor::ProcessorError& e) {
        return e.what();
    }
    return "<no error>";
}

int32_t indexOf(const char* name) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    for (int32_t i = 0; i < catalog.count(); ++i) {
        if (std::string(catalog.nameAt(i)) == name) {
            return i;
        }
    }
    return -1;
}

} // namespace

TEST(OperationCatalog, RegisterQueryCreate) {
    OperationCatalog& catalog = OperationCatalog::instance();
    const std::string name = "test.RegisterQueryCreate.threshold";
    StubSpec spec = specNamed(name);
    spec.arity = ChannelArity::Joint;
    spec.types = spec.operationTypes = DataTypeSet().add(DataType::Byte).add(DataType::Float32);
    spec.halo = spec.operationHalo = Halo::uniform(2);
    spec.tileRequirement = TileRequirement::WholeLevel;
    spec.workingSet = 24;
    spec.producesObjects = spec.operationProducesObjects = true;
    spec.reference = "Analytic: a unit test";
    spec.note = "O(n log n)";

    EXPECT_FALSE(catalog.isRegistered(name.c_str()));
    registerOnce(stub(spec));
    EXPECT_TRUE(catalog.isRegistered(name.c_str()));
    EXPECT_FALSE(catalog.isRegistered(nullptr));
    EXPECT_FALSE(catalog.isRegistered("test.RegisterQueryCreate.absent"));

    EXPECT_EQ(catalog.arity(name.c_str()), ChannelArity::Joint);
    EXPECT_TRUE(catalog.supportedTypes(name.c_str()) == spec.types);
    EXPECT_EQ(catalog.halo(name.c_str()).left, 2);
    EXPECT_EQ(catalog.halo(name.c_str()).bottom, 2);
    EXPECT_STREQ(catalog.correctnessReference(name.c_str()), "Analytic: a unit test");
    EXPECT_STREQ(catalog.complexityNote(name.c_str()), "O(n log n)");
    EXPECT_EQ(catalog.tileRequirement(name.c_str()), TileRequirement::WholeLevel);
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel(name.c_str()), 24);
    EXPECT_TRUE(catalog.producesObjects(name.c_str()));
    EXPECT_EQ(catalog.outputPlaneCount(name.c_str(), 3), 4);

    const OperationPtr op = catalog.create(name.c_str(), OperationParameters());
    ASSERT_NE(op, nullptr);
    EXPECT_EQ(op->name(), name);
    EXPECT_EQ(op->tileRequirement(), TileRequirement::WholeLevel);
}

TEST(OperationCatalog, DefaultFactoryDeclarations) {
    // A factory that overrides none of the whole-level, object and plane-count virtuals answers as Operation does.
    class Plain : public OperationFactory {
    public:
        OperationPtr create(const OperationParameters&) const override { return nullptr; }
        const char* name() const override { return "test.DefaultFactoryDeclarations.plain"; }
        ChannelArity arity() const override { return ChannelArity::PerChannel; }
        bool requiresUniformTypes() const override { return false; }
        DataTypeSet supportedTypes() const override { return DataTypeSet(); }
        Halo halo() const override { return Halo::none(); }
        const char* correctnessReference() const override { return "x"; }
        const char* complexityNote() const override { return ""; }
    } plain;
    EXPECT_EQ(plain.tileRequirement(), TileRequirement::Halo);
    EXPECT_EQ(plain.workingSetBytesPerLevelPixel(), 0);
    EXPECT_EQ(plain.workingSetBytesPerTile(), 0);
    EXPECT_FALSE(plain.producesObjects());
    EXPECT_EQ(plain.outputPlaneCount(5), 5);
}

TEST(OperationCatalog, RejectsBadFactories) {
    OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_THROW(catalog.registerFactory(nullptr), InvalidArgumentError);

    EXPECT_THROW(catalog.registerFactory(stub(specNamed(""))), InvalidArgumentError);

    StubSpec noReference = specNamed("test.RejectsBadFactories.noReference");
    noReference.reference = "";
    EXPECT_THROW(catalog.registerFactory(stub(noReference)), InvalidArgumentError);
    noReference.reference = nullptr;
    EXPECT_THROW(catalog.registerFactory(stub(noReference)), InvalidArgumentError);
    EXPECT_FALSE(catalog.isRegistered("test.RejectsBadFactories.noReference"));

    StubSpec noNote = specNamed("test.RejectsBadFactories.noNote");
    noNote.note = nullptr;
    EXPECT_THROW(catalog.registerFactory(stub(noNote)), InvalidArgumentError);
    EXPECT_FALSE(catalog.isRegistered("test.RejectsBadFactories.noNote"));

    // An empty complexity note is allowed; only a null one is not.
    StubSpec emptyNote = specNamed("test.RejectsBadFactories.emptyNote");
    emptyNote.note = "";
    registerOnce(stub(emptyNote));
    EXPECT_TRUE(catalog.isRegistered("test.RejectsBadFactories.emptyNote"));

    const std::string duplicate = "test.RejectsBadFactories.duplicate";
    registerOnce(stub(specNamed(duplicate)));
    const std::string message = messageOf([&] { catalog.registerFactory(stub(specNamed(duplicate))); });
    EXPECT_NE(message.find(duplicate), std::string::npos) << message;
    EXPECT_THROW(catalog.registerFactory(stub(specNamed(duplicate))), InvalidArgumentError);
}

TEST(OperationCatalog, UnknownNameIsNamed) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters parameters;
    EXPECT_THROW(catalog.create("test.nope", parameters), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { catalog.create("test.nope", parameters); }).find("test.nope"), std::string::npos);
    EXPECT_NE(messageOf([&] { catalog.arity("test.nope"); }).find("test.nope"), std::string::npos);
    EXPECT_THROW(catalog.supportedTypes("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.halo("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.correctnessReference("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.complexityNote("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.tileRequirement("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.workingSetBytesPerLevelPixel("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.producesObjects("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.outputPlaneCount("test.nope", 1), InvalidArgumentError);
    EXPECT_THROW(catalog.create(nullptr, parameters), InvalidArgumentError);
    EXPECT_THROW(catalog.arity(nullptr), InvalidArgumentError);
}

TEST(OperationCatalog, NamesAreSorted) {
    OperationCatalog& catalog = OperationCatalog::instance();
    registerOnce(stub(specNamed("test.NamesAreSorted.b")));
    registerOnce(stub(specNamed("test.NamesAreSorted.a")));
    const int32_t a = indexOf("test.NamesAreSorted.a");
    const int32_t b = indexOf("test.NamesAreSorted.b");
    ASSERT_GE(a, 0);
    ASSERT_GE(b, 0);
    EXPECT_LT(a, b);
    for (int32_t i = 1; i < catalog.count(); ++i) {
        EXPECT_LT(std::string(catalog.nameAt(i - 1)), std::string(catalog.nameAt(i)));
    }
    EXPECT_THROW(catalog.nameAt(-1), InvalidArgumentError);
    EXPECT_THROW(catalog.nameAt(catalog.count()), InvalidArgumentError);
}

TEST(OperationCatalog, CreatedOperationMustMatchItsFactory) {
    OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters parameters;

    StubSpec types = specNamed("test.CreatedOperationMustMatchItsFactory.types");
    types.operationTypes = DataTypeSet().add(DataType::UInt16);
    registerOnce(stub(types));
    EXPECT_THROW(catalog.create(types.name.c_str(), parameters), InternalError);
    EXPECT_NE(messageOf([&] { catalog.create(types.name.c_str(), parameters); }).find("supportedTypes"),
              std::string::npos);

    StubSpec objects = specNamed("test.CreatedOperationMustMatchItsFactory.objects");
    objects.operationProducesObjects = true;
    registerOnce(stub(objects));
    EXPECT_NE(messageOf([&] { catalog.create(objects.name.c_str(), parameters); }).find("producesObjects"),
              std::string::npos);

    // Parameter-dependent declarations are not compared: the factory describes the defaults.
    StubSpec tile = specNamed("test.CreatedOperationMustMatchItsFactory.tile");
    tile.operationHalo = Halo::uniform(3);
    registerOnce(std::make_shared<LyingFactory>(tile));
    const OperationPtr tolerated = catalog.create(tile.name.c_str(), parameters);
    ASSERT_NE(tolerated, nullptr);
    EXPECT_EQ(tolerated->halo().left, 3);
    EXPECT_EQ(catalog.halo(tile.name.c_str()).left, 0);

    StubSpec nothing = specNamed("test.CreatedOperationMustMatchItsFactory.null");
    nothing.returnNull = true;
    registerOnce(stub(nothing));
    EXPECT_THROW(catalog.create(nothing.name.c_str(), parameters), InternalError);
}

TEST(OperationCatalog, FactoryExceptionsBecomeInternalErrors) {
    OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters parameters;
    const std::string standard = "test.FactoryExceptionsBecomeInternalErrors.standard";
    const std::string other = "test.FactoryExceptionsBecomeInternalErrors.other";
    registerOnce(std::make_shared<ThrowingFactory>(specNamed(standard), true));
    registerOnce(std::make_shared<ThrowingFactory>(specNamed(other), false));
    for (const std::string& name : {standard, other}) {
        try {
            catalog.create(name.c_str(), parameters);
            ADD_FAILURE() << name << ": no exception";
        } catch (const InternalError& e) {
            EXPECT_NE(std::string(e.what()).find("failed in its factory"), std::string::npos);
            EXPECT_STREQ(e.operationName(), name.c_str());
            ASSERT_NE(e.cause(), nullptr);
            EXPECT_EQ(std::string(e.cause()),
                      name == standard ? "factory exploded" : "an exception not derived from std::exception");
        }
    }
}

TEST(OperationCatalog, SupportMatrixMatchesTheRuntimeContract) {
    ts::registerTestOperations();
    registerOnce(thirdparty::makeInvertFactory());
    StubSpec everything = specNamed("test.SupportMatrix.everything");
    everything.types = everything.operationTypes = DataTypeSet::all();
    registerOnce(stub(everything));
    OperationCatalog& catalog = OperationCatalog::instance();

    const auto path = std::filesystem::temp_directory_path() / "slideio_processor_support_matrix_test.csv";
    const int64_t written = catalog.writeSupportMatrix(path.u8string().c_str());

    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(path);
    EXPECT_EQ(written, static_cast<int64_t>(text.size()));
    EXPECT_EQ(text.find('\r'), std::string::npos);
    ASSERT_FALSE(text.empty());
    EXPECT_EQ(text.back(), '\n');

    std::vector<std::string> lines;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);) {
        lines.push_back(line);
    }
    ASSERT_EQ(static_cast<int32_t>(lines.size()), catalog.count() + 1);
    EXPECT_EQ(lines[0], "operation,Byte,Int8,UInt16,Int16,UInt32,Int32,UInt64,Int64,Float16,Float32,Float64");

    const DataType types[] = {DataType::Byte,   DataType::Int8,    DataType::UInt16,  DataType::Int16,
                              DataType::UInt32, DataType::Int32,   DataType::UInt64,  DataType::Int64,
                              DataType::Float16, DataType::Float32, DataType::Float64};
    const auto& backend = slideio::processor::Backend::instance();
    for (int32_t i = 0; i < catalog.count(); ++i) {
        const std::string name = catalog.nameAt(i);
        const std::string& line = lines[static_cast<size_t>(i) + 1];
        std::vector<std::string> cells;
        std::istringstream row(line);
        for (std::string cell; std::getline(row, cell, ',');) {
            cells.push_back(cell);
        }
        ASSERT_EQ(cells.size(), 12u) << line;
        EXPECT_EQ(cells[0], name);
        for (size_t t = 0; t < 11; ++t) {
            const bool accepted = detail::operationAccepts(catalog.supportedTypes(name.c_str()), types[t]);
            EXPECT_EQ(cells[t + 1], accepted ? "yes" : "no") << name << " column " << t + 1;
            if (types[t] == DataType::UInt32 && !backend.supports(DataType::UInt32)) {
                EXPECT_EQ(cells[t + 1], "no") << name;
            }
        }
        if (name == "test.SupportMatrix.everything") {
            // Declares every type, so its row is exactly what the backend computes.
            for (size_t t = 0; t < 11; ++t) {
                EXPECT_EQ(cells[t + 1], backend.supports(types[t]) ? "yes" : "no") << "column " << t + 1;
            }
        }
    }
}

TEST(OperationCatalog, OperationAcceptsNeedsBothTheDeclarationAndTheBackend) {
    const DataTypeSet declared = DataTypeSet().add(DataType::Byte).add(DataType::UInt32);
    EXPECT_TRUE(detail::operationAccepts(declared, DataType::Byte));
    EXPECT_FALSE(detail::operationAccepts(declared, DataType::UInt16));
    EXPECT_EQ(detail::operationAccepts(declared, DataType::UInt32),
              slideio::processor::Backend::instance().supports(DataType::UInt32));
    EXPECT_FALSE(detail::operationAccepts(DataTypeSet::all(), DataType::Unknown));
}

TEST(OperationCatalog, SupportMatrixReportsAnUnwritablePath) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const auto path = std::filesystem::temp_directory_path() / "slideio_processor_no_such_dir" / "matrix.csv";
    const std::string text = path.u8string();
    EXPECT_THROW(catalog.writeSupportMatrix(text.c_str()), IoError);
    const std::string message = messageOf([&] { catalog.writeSupportMatrix(text.c_str()); });
    EXPECT_EQ(message, "OperationCatalog::writeSupportMatrix: cannot open the file for writing (" + text + ")");
    EXPECT_THROW(catalog.writeSupportMatrix(nullptr), InvalidArgumentError);
    EXPECT_THROW(catalog.writeSupportMatrix(""), InvalidArgumentError);
}

TEST(OperationCatalog, ConformanceHelperPassesForTestOperations) {
    ts::registerTestOperations();
    ts::expectConformant("test.threshold");
    ts::expectConformant("test.boxMean");
    ts::expectConformant("test.components");
    EXPECT_TRUE(OperationCatalog::instance().producesObjects("test.components"));
    EXPECT_FALSE(OperationCatalog::instance().producesObjects("test.threshold"));
}

TEST(OperationCatalog, ThirdPartyOperationRoundTripsThroughTheCatalog) {
    registerOnce(thirdparty::makeInvertFactory());
    ts::expectConformant("thirdparty.invert");
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationPtr op = catalog.create("thirdparty.invert", OperationParameters().setInt("bias", 7));
    int64_t bias = 0;
    EXPECT_TRUE(op->parameters().getInt("bias", bias));
    EXPECT_EQ(bias, 7);
    EXPECT_EQ(catalog.halo("thirdparty.invert").top, 1);
}

TEST(OperationCatalog, ThreadSafeQueries) {
    ts::registerTestOperations();
    OperationCatalog& catalog = OperationCatalog::instance();
    std::atomic<int32_t> failures{0};
    std::atomic<bool> go{false};

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            while (!go.load()) {
            }
            for (int i = 0; i < 200; ++i) {
                try {
                    const OperationPtr op = catalog.create("test.threshold", OperationParameters());
                    if (op == nullptr || !catalog.isRegistered("test.components") || catalog.count() <= 0 ||
                        catalog.arity("test.boxMean") != ChannelArity::PerChannel ||
                        catalog.nameAt(0) == nullptr) {
                        ++failures;
                    }
                } catch (...) {
                    ++failures;
                }
            }
        });
    }
    threads.emplace_back([&] {
        while (!go.load()) {
        }
        for (int i = 0; i < 100; ++i) {
            try {
                registerOnce(stub(specNamed("test.ThreadSafeQueries.n" + std::to_string(i))));
            } catch (...) {
                ++failures;
            }
        }
    });
    go = true;
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(failures.load(), 0);
}

TEST(OperationCatalog, ParameterDependentDeclarationsComeFromTheInstance) {
    ts::registerTestOperations();
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationPtr op = catalog.create("test.boxMean", OperationParameters().setInt("radius", 5));
    ASSERT_NE(op, nullptr);
    EXPECT_EQ(op->halo().left, 5);
    EXPECT_EQ(op->halo().bottom, 5);
    // The catalog answers for the default parameters (radius 1).
    EXPECT_EQ(catalog.halo("test.boxMean").left, 1);
}

namespace {

// A factory whose operations may vary between runs.
class NondeterministicFactory : public StubFactory {
public:
    using StubFactory::StubFactory;
    bool isDeterministic() const override { return false; }
};

} // namespace

TEST(OperationCatalog, DeterministicByDefault) {
    // A factory that does not override isDeterministic() is deterministic; the built-ins do not override it.
    OperationFactoryPtr plain = stub(specNamed("test.DeterministicByDefault.plain"));
    EXPECT_TRUE(plain->isDeterministic());
    registerOnce(plain);
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_TRUE(catalog.isDeterministic("test.DeterministicByDefault.plain"));
    if (catalog.isRegistered("segment.contours")) {
        EXPECT_TRUE(catalog.isDeterministic("segment.contours"));
    }
    EXPECT_THROW(catalog.isDeterministic("test.DeterministicByDefault.unknown"), InvalidArgumentError);
    EXPECT_THROW(catalog.isDeterministic(nullptr), InvalidArgumentError);
}

TEST(OperationCatalog, ReportsANondeterministicFactory) {
    registerOnce(std::make_shared<NondeterministicFactory>(specNamed("test.ReportsANondeterministicFactory.gpu")));
    EXPECT_FALSE(OperationCatalog::instance().isDeterministic("test.ReportsANondeterministicFactory.gpu"));
}

namespace {
class OriginTextFactory : public OperationFactory {
public:
    OperationPtr create(const OperationParameters&) const override { return nullptr; }
    const char* name() const override { return "test.OperationOrigin.catalog"; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet(); }
    Halo halo() const override { return Halo::none(); }
    const char* correctnessReference() const override { return "x"; }
    const char* complexityNote() const override { return ""; }
    const char* origin() const override { return "lab.models:Seg 1.0"; }
};
} // namespace

TEST(OperationOrigin, CatalogReportsOrigin) {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered("test.OperationOrigin.catalog")) {
        catalog.registerFactory(std::make_shared<OriginTextFactory>());
    }
    EXPECT_STREQ(catalog.origin("test.OperationOrigin.catalog"), "lab.models:Seg 1.0");
    EXPECT_STREQ(catalog.origin("segment.contours"), "");
    EXPECT_THROW(catalog.origin("test.OperationOrigin.unknown"), InvalidArgumentError);
    EXPECT_THROW(catalog.origin(nullptr), InvalidArgumentError);
}

namespace {

// A StubFactory that declares a description and parameters.
class DescribedFactory : public StubFactory {
public:
    DescribedFactory(StubSpec spec, const char* description, std::vector<ParameterDescriptor> parameters)
        : StubFactory(std::move(spec)), description_(description), parameters_(std::move(parameters)) {}
    const char* description() const override { return description_; }
    int32_t parameterCount() const override { return static_cast<int32_t>(parameters_.size()); }
    const ParameterDescriptor& parameterAt(int32_t index) const override {
        return parameters_.at(static_cast<size_t>(index));
    }

private:
    const char* description_;
    std::vector<ParameterDescriptor> parameters_;
};

// A factory whose outputPlaneCount() is given by a function.
class PlaneCountFactory : public StubFactory {
public:
    PlaneCountFactory(const std::string& name, int32_t (*planes)(int32_t))
        : StubFactory(specNamed(name)), planes_(planes) {}
    int32_t outputPlaneCount(int32_t n) const override { return planes_(n); }

private:
    int32_t (*planes_)(int32_t);
};

// The whole text a fill-caller-buffer method writes.
template <typename Fill>
std::string filled(Fill&& fill) {
    const int32_t length = fill(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '#');
    EXPECT_EQ(fill(text.data(), length + 1), length);
    EXPECT_EQ(text.back(), '\0');
    text.pop_back();
    return text;
}

std::string describe(const std::string& name) {
    return filled([&](char* buffer, int32_t capacity) {
        return OperationCatalog::instance().describe(name.c_str(), buffer, capacity);
    });
}

std::string describeAll() {
    return filled([](char* buffer, int32_t capacity) {
        return OperationCatalog::instance().describeAll(buffer, capacity);
    });
}

} // namespace

namespace {

// A factory whose declarations are swapped between parameterCount() calls, as when a class
// is redefined in a binding: only forEachParameter() answers with one consistent set.
class SwappingFactory : public StubFactory {
public:
    explicit SwappingFactory(StubSpec spec) : StubFactory(std::move(spec)) {
        parameters_.push_back(ParameterDescriptor::integer("a").defaultInt(1));
        parameters_.push_back(ParameterDescriptor::text("b").required());
    }
    int32_t parameterCount() const override { return calls_++ == 0 ? 2 : 0; }
    const ParameterDescriptor& parameterAt(int32_t) const override {
        throw std::runtime_error("the declarations were swapped");
    }
    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) {
            visit(parameter, context);
        }
    }

private:
    mutable std::atomic<int32_t> calls_{0};
    std::vector<ParameterDescriptor> parameters_;
};

void collectName(const ParameterDescriptor& parameter, void* context) {
    static_cast<std::vector<std::string>*>(context)->push_back(parameter.name());
}

} // namespace

TEST(OperationCatalog, DescribeReadsAFactoryThroughOneVisit) {
    const std::string name = "test.DescribeReadsAFactoryThroughOneVisit.swapping";
    registerOnce(std::make_shared<SwappingFactory>(specNamed(name)));
    const std::string text = describe(name);
    rapidjson::Document json;
    json.Parse(text.c_str());
    ASSERT_FALSE(json.HasParseError());
    const rapidjson::Value& schema = json["parameters"];
    const rapidjson::Value& properties = schema["properties"];
    ASSERT_EQ(properties.MemberCount(), 2u);
    EXPECT_STREQ(properties.MemberBegin()->name.GetString(), "a");
    EXPECT_STREQ((properties.MemberBegin() + 1)->name.GetString(), "b");
    ASSERT_TRUE(schema["required"].IsArray());
    ASSERT_EQ(schema["required"].Size(), 1u);
    EXPECT_STREQ(schema["required"][0].GetString(), "b");
}

TEST(OperationCatalog, ForEachParameterByNameVisitsInIndexOrder) {
    const std::string name = "test.ForEachParameterByNameVisitsInIndexOrder.described";
    std::vector<ParameterDescriptor> parameters;
    parameters.push_back(ParameterDescriptor::real("sigma").defaultReal(1.5));
    parameters.push_back(ParameterDescriptor::layerBinding("nuclei").required());
    parameters.push_back(ParameterDescriptor::integer("alpha").defaultInt(2));
    registerOnce(std::make_shared<DescribedFactory>(specNamed(name), "Blurs.", std::move(parameters)));

    const OperationCatalog& catalog = OperationCatalog::instance();
    std::vector<std::string> names;
    catalog.forEachParameter(name.c_str(), &collectName, &names);
    EXPECT_EQ(names, (std::vector<std::string>{"sigma", "nuclei", "alpha"}));

    EXPECT_THROW(catalog.forEachParameter("test.ForEachParameter.unknown", &collectName, &names),
                 InvalidArgumentError);
    EXPECT_THROW(catalog.forEachParameter(nullptr, &collectName, &names), InvalidArgumentError);
    EXPECT_EQ(names.size(), 3u);
}

TEST(OperationCatalog, ThirdPartyFactoryDescribesThroughTheDefaultVisitor) {
    registerOnce(thirdparty::makeInvertFactory());
    const OperationCatalog& catalog = OperationCatalog::instance();
    std::vector<std::string> names;
    catalog.forEachParameter("thirdparty.invert", &collectName, &names);
    EXPECT_EQ(static_cast<int32_t>(names.size()), catalog.parameterCount("thirdparty.invert"));
    EXPECT_NE(describe("thirdparty.invert")
                  .find(R"("type":"object","properties":{},"required":[],"additionalProperties":false})"),
              std::string::npos);
}

TEST(OperationCatalog, DescribeWritesTheDocumentedShape) {
    const std::string name = "test.DescribeWritesTheDocumentedShape.blur";
    StubSpec spec = specNamed(name);
    spec.arity = ChannelArity::Joint;
    spec.types = DataTypeSet().add(DataType::Float32).add(DataType::Byte);
    spec.halo = Halo{1, 5, 4, 2};
    spec.producesObjects = true;
    spec.reference = "Analytic: \"quoted\"";
    std::vector<ParameterDescriptor> parameters;
    parameters.push_back(ParameterDescriptor::real("sigma").description("Blur width.").unit("px").defaultReal(1.5));
    parameters.push_back(ParameterDescriptor::layerBinding("nuclei").required());
    registerOnce(std::make_shared<DescribedFactory>(spec, "Blurs a plane.", std::move(parameters)));

    // The halo's figures are the wider side of each axis; the stub gives n + 1 planes.
    const std::string expected =
        R"({"name":"test.DescribeWritesTheDocumentedShape.blur","kind":"operation",)"
        R"("description":"Blurs a plane.","arity":"Joint",)"
        R"("supportedTypes":["Byte","Float32"],"requiresUniformTypes":false,"halo":{"x":4,"y":5},)"
        R"("producesObjects":true,"isDeterministic":true,"origin":"",)"
        R"j("correctnessReference":"Analytic: \"quoted\"","complexityNote":"O(n)","outputPlaneCount":2,)j"
        R"("figuresFor":"defaults","parameters":{"$schema":"https://json-schema.org/draft/2020-12/schema",)"
        R"("type":"object","properties":{)"
        R"("sigma":{"type":"number","default":1.5,"description":"Blur width.","x-unit":"px"},)"
        R"("nuclei":{"type":"string","x-kind":"layerBinding"}},)"
        R"("required":["nuclei"],"additionalProperties":false}})";
    EXPECT_EQ(describe(name), expected);

    // An undersized buffer holds the start of the text, terminated; the full length is still returned.
    const OperationCatalog& catalog = OperationCatalog::instance();
    char small[9] = {};
    EXPECT_EQ(catalog.describe(name.c_str(), small, sizeof(small)), static_cast<int32_t>(expected.size()));
    EXPECT_STREQ(small, R"({"name":)");

    EXPECT_STREQ(catalog.description(name.c_str()), "Blurs a plane.");
    ASSERT_EQ(catalog.parameterCount(name.c_str()), 2);
    EXPECT_STREQ(catalog.parameterAt(name.c_str(), 1).name(), "nuclei");
}

TEST(OperationCatalog, DescribeOfAFactoryWithoutDeclarations) {
    const std::string name = "test.DescribeOfAFactoryWithoutDeclarations.plain";
    registerOnce(stub(specNamed(name)));
    EXPECT_EQ(describe(name),
              R"({"name":"test.DescribeOfAFactoryWithoutDeclarations.plain","kind":"operation",)"
              R"("description":"","arity":"PerChannel",)"
              R"("supportedTypes":["Byte"],"requiresUniformTypes":false,"halo":{"x":0,"y":0},)"
              R"("producesObjects":false,"isDeterministic":true,"origin":"",)"
              R"j("correctnessReference":"Analytic","complexityNote":"O(n)","outputPlaneCount":2,)j"
              R"("figuresFor":"defaults","parameters":{"$schema":"https://json-schema.org/draft/2020-12/schema",)"
              R"("type":"object","properties":{},"required":[],"additionalProperties":false}})");

    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_STREQ(catalog.description(name.c_str()), "");
    EXPECT_EQ(catalog.parameterCount(name.c_str()), 0);
    EXPECT_EQ(messageOf([&] { catalog.parameterAt(name.c_str(), 0); }),
              "OperationFactory::parameterAt: index out of range");
    EXPECT_THROW(catalog.parameterAt(name.c_str(), 0), InvalidArgumentError);
}

TEST(OperationCatalog, DescribeAllIsAnArrayInNameOrder) {
    ts::registerTestOperations();
    registerOnce(stub(specNamed("test.DescribeAllIsAnArrayInNameOrder.b")));
    registerOnce(stub(specNamed("test.DescribeAllIsAnArrayInNameOrder.a")));
    const OperationCatalog& catalog = OperationCatalog::instance();

    const std::string json = describeAll();
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError());
    ASSERT_TRUE(document.IsArray());
    ASSERT_EQ(static_cast<int32_t>(document.Size()), catalog.count() + catalog.ruleCount());
    std::string joined = "[";
    for (int32_t i = 0; i < catalog.count(); ++i) {
        const std::string name = document[static_cast<rapidjson::SizeType>(i)]["name"].GetString();
        EXPECT_EQ(name, catalog.nameAt(i));
        if (i > 0) {
            EXPECT_LT(std::string(catalog.nameAt(i - 1)), name);
            joined += ',';
        }
        joined += describe(name);
    }
    for (int32_t i = 0; i < catalog.ruleCount(); ++i) {
        joined += ',' + describe(catalog.ruleNameAt(i));
    }
    EXPECT_EQ(json, joined + "]");
}

TEST(OperationCatalog, DescribeUnknownNameIsNamed) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_THROW(catalog.describe("test.nope", nullptr, 0), InvalidArgumentError);
    EXPECT_EQ(messageOf([&] { catalog.describe("test.nope", nullptr, 0); }),
              "OperationCatalog::describe: no operation named 'test.nope' is registered");
    EXPECT_THROW(catalog.describe(nullptr, nullptr, 0), InvalidArgumentError);
    EXPECT_THROW(catalog.description("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.parameterCount("test.nope"), InvalidArgumentError);
    EXPECT_THROW(catalog.parameterAt("test.nope", 0), InvalidArgumentError);
}

TEST(OperationCatalog, DescribeWrapsAFactoryException) {
    // The factory stays in the catalog for the other tests, so it throws only while asked to.
    static std::atomic<bool> explode{false};
    class Exploding : public StubFactory {
    public:
        using StubFactory::StubFactory;
        const char* description() const override {
            if (explode) {
                throw std::runtime_error("description exploded");
            }
            return "";
        }
    };
    const std::string name = "test.DescribeWrapsAFactoryException.exploding";
    registerOnce(std::make_shared<Exploding>(specNamed(name)));
    const OperationCatalog& catalog = OperationCatalog::instance();
    explode = true;
    try {
        catalog.describe(name.c_str(), nullptr, 0);
        ADD_FAILURE() << "no exception";
    } catch (const InternalError& e) {
        EXPECT_STREQ(e.cause(), "description exploded");
    }
    EXPECT_THROW(catalog.describeAll(nullptr, 0), InternalError);
    explode = false;
    // The failure left the catalog usable.
    registerOnce(stub(specNamed("test.DescribeWrapsAFactoryException.after")));
    EXPECT_GT(catalog.describeAll(nullptr, 0), 0);
}

TEST(OperationCatalog, DescribeReadsAFactoryOutsideTheLock) {
    // A declaration may register an operation, which takes the exclusive lock: this hangs if describe() or
    // describeAll() holds the shared one.
    class Reentrant : public StubFactory {
    public:
        using StubFactory::StubFactory;
        const char* description() const override {
            registerOnce(stub(specNamed("test.DescribeReadsAFactoryOutsideTheLock.byDescribe" +
                                        std::to_string(registered++ % 2))));
            return "";
        }

    private:
        mutable std::atomic<int32_t> registered{0};
    };
    const std::string name = "test.DescribeReadsAFactoryOutsideTheLock.reentrant";
    registerOnce(std::make_shared<Reentrant>(specNamed(name)));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_GT(catalog.describe(name.c_str(), nullptr, 0), 0);
    EXPECT_TRUE(catalog.isRegistered("test.DescribeReadsAFactoryOutsideTheLock.byDescribe0"));
    EXPECT_GT(catalog.describeAll(nullptr, 0), 0);
    EXPECT_TRUE(catalog.isRegistered("test.DescribeReadsAFactoryOutsideTheLock.byDescribe1"));
}

TEST(OperationCatalog, PerInputPlaneVersusFixedOutputPlaneCount) {
    const auto figure = [](const std::string& suffix, int32_t (*planes)(int32_t)) {
        const std::string name = "test.PerInputPlaneVersusFixedOutputPlaneCount." + suffix;
        registerOnce(std::make_shared<PlaneCountFactory>(name, planes));
        const std::string json = describe(name);
        const std::string key = "\"outputPlaneCount\":";
        const size_t start = json.find(key) + key.size();
        return json.substr(start, json.find(',', start) - start);
    };
    EXPECT_EQ(figure("same", [](int32_t n) { return n; }), "\"perInputPlane\"");
    EXPECT_EQ(figure("one", [](int32_t) { return 1; }), "1");
    EXPECT_EQ(figure("three", [](int32_t) { return 3; }), "3");
    // A factory may refuse a plane count: the count it accepts answers, and null when it accepts neither.
    EXPECT_EQ(figure("onlyThree",
                     [](int32_t n) {
                         if (n != 3) {
                             throw InvalidArgumentError("takes three planes");
                         }
                         return 2;
                     }),
              "2");
    EXPECT_EQ(figure("onlyOne",
                     [](int32_t n) {
                         if (n != 1) {
                             throw InvalidArgumentError("takes one plane");
                         }
                         return 1;
                     }),
              "1");
    EXPECT_EQ(figure("onlyTwo",
                     [](int32_t n) {
                         if (n != 2) {
                             throw InvalidArgumentError("takes two planes");
                         }
                         return 1;
                     }),
              "null");
}

TEST(OperationCatalog, EveryDescribedParametersMemberIsAWellFormedSchema) {
    ts::registerTestOperations();
    std::vector<ParameterDescriptor> parameters;
    parameters.push_back(ParameterDescriptor::integer("radius").defaultInt(1).minimum(0));
    parameters.push_back(ParameterDescriptor::rasterBinding("raster").required());
    registerOnce(std::make_shared<DescribedFactory>(specNamed("test.EveryDescribedParameters.declared"), "Declares.",
                                                    std::move(parameters)));
    const OperationCatalog& catalog = OperationCatalog::instance();
    for (int32_t i = 0; i < catalog.count(); ++i) {
        ts::expectDescribedParametersSchema(describe(catalog.nameAt(i)));
    }
}

TEST(OperationCatalog, RuleFactoryRegistersDescribesAndCreates) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const std::string name = ts::registerTestRule();
    EXPECT_TRUE(catalog.isRule(name.c_str()));
    EXPECT_FALSE(catalog.isRegistered(name.c_str()));
    EXPECT_FALSE(catalog.isRule(nullptr));
    EXPECT_FALSE(catalog.isRule("object.test.absent"));

    EXPECT_EQ(describe(name),
              R"({"name":"object.test.flag","kind":"objectRule","description":"Flags.",)"
              R"("correctnessReference":"Analytic","writesRaster":null,"figuresFor":"defaults",)"
              R"("parameters":{"$schema":"https://json-schema.org/draft/2020-12/schema","type":"object",)"
              R"("properties":{"label":{"type":"string"}},"required":["label"],"additionalProperties":false}})");
    ts::expectDescribedParametersSchema(describe(name));

    std::vector<std::string> names;
    catalog.forEachParameter(name.c_str(), &collectName, &names);
    EXPECT_EQ(names, std::vector<std::string>{"label"});

    const ObjectRulePtr rule = catalog.createRule(name.c_str(), OperationParameters().setString("label", "x"));
    ASSERT_NE(rule, nullptr);
    EXPECT_EQ(rule->name(), name);
}

TEST(OperationCatalog, DescribeOfARuleWithoutARasterHasNullWritesRaster) {
    rapidjson::Document doc;
    doc.Parse(describe(ts::registerTestRule()).c_str());
    ASSERT_TRUE(doc.IsObject());
    ASSERT_TRUE(doc.HasMember("writesRaster"));
    EXPECT_TRUE(doc["writesRaster"].IsNull());
    const auto writes = doc.FindMember("writesRaster");
    EXPECT_STREQ((writes - 1)->name.GetString(), "correctnessReference");
    EXPECT_STREQ((writes + 1)->name.GetString(), "figuresFor");
}

TEST(OperationCatalog, DescribeOfARuleWritingARasterNamesItsFormat) {
    rapidjson::Document doc;
    doc.Parse(describe(ts::registerRasterTestRule()).c_str());
    ASSERT_TRUE(doc.IsObject());
    ASSERT_TRUE(doc.HasMember("writesRaster"));
    ASSERT_TRUE(doc["writesRaster"].IsObject());
    EXPECT_STREQ(doc["writesRaster"]["type"].GetString(), "Float64");
    EXPECT_EQ(doc["writesRaster"]["planes"].GetInt(), 1);
}

TEST(OperationCatalog, RuleWritesRasterAnswersFromTheRuleFactory) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    DataType type = DataType::Unknown;
    int32_t planeCount = 0;
    EXPECT_FALSE(catalog.ruleWritesRaster(ts::registerTestRule(), type, planeCount));
    EXPECT_EQ(type, DataType::Unknown);
    EXPECT_EQ(planeCount, 0);
    ASSERT_TRUE(catalog.ruleWritesRaster(ts::registerRasterTestRule(), type, planeCount));
    EXPECT_EQ(type, DataType::Float64);
    EXPECT_EQ(planeCount, 1);
    EXPECT_THROW(catalog.ruleWritesRaster("object.test.unknown", type, planeCount), InvalidArgumentError);
}

TEST(OperationCatalog, CreateRuleRefusesAnOperationAndViceVersa) {
    ts::registerTestOperations();
    const std::string rule = ts::registerTestRule();
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters parameters;

    EXPECT_THROW(catalog.createRule("test.threshold", parameters), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { catalog.createRule("test.threshold", parameters); })
                  .find("'test.threshold' is an operation, not an object rule"),
              std::string::npos);
    EXPECT_THROW(catalog.create(rule.c_str(), parameters), InvalidArgumentError);
    EXPECT_NE(messageOf([&] { catalog.create(rule.c_str(), parameters); })
                  .find("'object.test.flag' is an object rule, not an operation"),
              std::string::npos);
    // A figure only an operation has is refused the same way.
    EXPECT_NE(messageOf([&] { catalog.halo(rule.c_str()); }).find("is an object rule, not an operation"),
              std::string::npos);

    EXPECT_THROW(catalog.createRule("object.test.absent", parameters), InvalidArgumentError);
    EXPECT_EQ(messageOf([&] { catalog.createRule("object.test.absent", parameters); }),
              "OperationCatalog::createRule: no object rule named 'object.test.absent' is registered");
    EXPECT_THROW(catalog.createRule(nullptr, parameters), InvalidArgumentError);
}

TEST(OperationCatalog, RuleNamesMustStartWithObject) {
    OperationCatalog& catalog = OperationCatalog::instance();
    for (const char* name : {"segment.x", "object", "objects.x", ""}) {
        EXPECT_THROW(catalog.registerRuleFactory(std::make_shared<ts::FlagRuleFactory>(name)), InvalidArgumentError)
            << name;
        EXPECT_FALSE(catalog.isRule(name)) << name;
    }
    const std::string message =
        messageOf([&] { catalog.registerRuleFactory(std::make_shared<ts::FlagRuleFactory>("segment.x")); });
    EXPECT_NE(message.find("'segment.x'"), std::string::npos) << message;
    EXPECT_NE(message.find("object."), std::string::npos) << message;
}

TEST(OperationCatalog, RejectsBadRuleFactories) {
    OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_THROW(catalog.registerRuleFactory(nullptr), InvalidArgumentError);
    for (const char* reference : {"", static_cast<const char*>(nullptr)}) {
        EXPECT_THROW(catalog.registerRuleFactory(
                         std::make_shared<ts::FlagRuleFactory>("object.test.noReference", reference)),
                     InvalidArgumentError);
    }
    EXPECT_FALSE(catalog.isRule("object.test.noReference"));

    // A name is taken once, whichever map holds it.
    const std::string rule = ts::registerTestRule();
    EXPECT_THROW(catalog.registerRuleFactory(std::make_shared<ts::FlagRuleFactory>(rule)), InvalidArgumentError);
    EXPECT_THROW(catalog.registerFactory(stub(specNamed(rule))), InvalidArgumentError);
    EXPECT_FALSE(catalog.isRegistered(rule.c_str()));
    const std::string operation = "object.test.takenByAnOperation";
    registerOnce(stub(specNamed(operation)));
    EXPECT_THROW(catalog.registerRuleFactory(std::make_shared<ts::FlagRuleFactory>(operation)),
                 InvalidArgumentError);
    EXPECT_FALSE(catalog.isRule(operation.c_str()));
}

TEST(OperationCatalog, RuleNamesAreSorted) {
    ts::registerRuleOnce(std::make_shared<ts::FlagRuleFactory>("object.test.sorted.b"));
    ts::registerRuleOnce(std::make_shared<ts::FlagRuleFactory>("object.test.sorted.a"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_GE(catalog.ruleCount(), 2);
    for (int32_t i = 1; i < catalog.ruleCount(); ++i) {
        EXPECT_LT(std::string(catalog.ruleNameAt(i - 1)), std::string(catalog.ruleNameAt(i)));
    }
    EXPECT_THROW(catalog.ruleNameAt(-1), InvalidArgumentError);
    EXPECT_THROW(catalog.ruleNameAt(catalog.ruleCount()), InvalidArgumentError);
}

TEST(OperationCatalog, DescribeAllListsOperationsThenRules) {
    ts::registerTestOperations();
    ts::registerTestRule();
    const OperationCatalog& catalog = OperationCatalog::instance();
    rapidjson::Document document;
    document.Parse(describeAll().c_str());
    ASSERT_TRUE(document.IsArray());
    ASSERT_EQ(static_cast<int32_t>(document.Size()), catalog.count() + catalog.ruleCount());
    for (int32_t i = 0; i < catalog.count() + catalog.ruleCount(); ++i) {
        const rapidjson::Value& entry = document[static_cast<rapidjson::SizeType>(i)];
        const bool isRule = i >= catalog.count();
        EXPECT_STREQ(entry["name"].GetString(), isRule ? catalog.ruleNameAt(i - catalog.count()) : catalog.nameAt(i));
        EXPECT_STREQ(entry["kind"].GetString(), isRule ? "objectRule" : "operation");
    }
}

TEST(OperationCatalog, ABadRuleFactoryBecomesAnInternalError) {
    enum class Fault { Null, OtherName, Throws };
    class Faulty : public ts::FlagRuleFactory {
    public:
        Faulty(const char* name, Fault fault) : FlagRuleFactory(name), fault_(fault) {}
        ObjectRulePtr create(const OperationParameters&) const override {
            if (fault_ == Fault::Throws) {
                throw std::runtime_error("rule exploded");
            }
            return fault_ == Fault::Null ? nullptr : std::make_unique<ts::FlagRule>("object.test.other", "");
        }

    private:
        Fault fault_;
    };
    ts::registerRuleOnce(std::make_shared<Faulty>("object.test.faulty.null", Fault::Null));
    ts::registerRuleOnce(std::make_shared<Faulty>("object.test.faulty.name", Fault::OtherName));
    ts::registerRuleOnce(std::make_shared<Faulty>("object.test.faulty.throws", Fault::Throws));
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters parameters;
    EXPECT_THROW(catalog.createRule("object.test.faulty.null", parameters), InternalError);
    EXPECT_THROW(catalog.createRule("object.test.faulty.name", parameters), InternalError);
    try {
        catalog.createRule("object.test.faulty.throws", parameters);
        ADD_FAILURE() << "no exception";
    } catch (const InternalError& e) {
        EXPECT_STREQ(e.cause(), "rule exploded");
    }
}
