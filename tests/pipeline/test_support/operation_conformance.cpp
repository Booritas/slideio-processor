// Requirements: UR-EXT-1, UR-EXT-5, UR-ALG-4, UR-ALG-9, UR-STG-4, UR-SEG-11
#include <pipeline/test_support/operation_conformance.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

#include <pipeline/detail/parameters_json.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <cstring>
#include <string>

namespace slideio::processor::testing_support {

namespace {

bool sameHalo(const Halo& a, const Halo& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

void expectSameDeclarations(const Operation& a, const Operation& b) {
    EXPECT_STREQ(a.name(), b.name());
    EXPECT_EQ(a.arity(), b.arity());
    EXPECT_EQ(a.requiresUniformTypes(), b.requiresUniformTypes());
    EXPECT_TRUE(a.supportedTypes() == b.supportedTypes());
    EXPECT_TRUE(sameHalo(a.halo(), b.halo()));
    EXPECT_EQ(a.tileRequirement(), b.tileRequirement());
    EXPECT_EQ(a.workingSetBytesPerLevelPixel(), b.workingSetBytesPerLevelPixel());
    EXPECT_EQ(a.producesObjects(), b.producesObjects());
    EXPECT_EQ(a.workingSetBytesPerTile(), b.workingSetBytesPerTile());
    // An operation refuses a plane count it does not take by throwing; -1 here.
    const auto planesOf = [](const Operation& op, int32_t n) {
        try {
            return op.outputPlaneCount(n);
        } catch (const ProcessorError&) {
            return -1;
        }
    };
    for (int32_t n = 1; n <= 4; ++n) {
        EXPECT_EQ(planesOf(a, n), planesOf(b, n)) << "outputPlaneCount(" << n << ")";
    }
}

} // namespace

void expectConformant(const char* name, const OperationParameters& parameters) {
    SCOPED_TRACE(std::string("operation ") + (name != nullptr ? name : "(null)"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRegistered(name));

    const OperationPtr op = catalog.create(name, parameters);
    ASSERT_NE(op, nullptr);
    EXPECT_STREQ(op->name(), name);
    EXPECT_EQ(op->arity(), catalog.arity(name));
    EXPECT_TRUE(op->supportedTypes() == catalog.supportedTypes(name));
    EXPECT_EQ(op->producesObjects(), catalog.producesObjects(name));

    const OperationPtr again = catalog.create(op->name(), op->parameters());
    ASSERT_NE(again, nullptr);
    expectSameDeclarations(*op, *again);
    EXPECT_TRUE(detail::parametersEqual(op->parameters(), again->parameters()));
}

void expectDescribedParametersSchema(const std::string& json) {
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError()) << json;
    ASSERT_TRUE(document.IsObject() && document.HasMember("name") && document.HasMember("parameters")) << json;
    const char* name = document["name"].GetString();
    SCOPED_TRACE(name);
    const rapidjson::Value& schema = document["parameters"];
    ASSERT_TRUE(schema.IsObject());
    ASSERT_EQ(schema.MemberCount(), 5u);
    for (const char* member : {"$schema", "type", "properties", "required", "additionalProperties"}) {
        ASSERT_TRUE(schema.HasMember(member)) << member;
    }
    EXPECT_STREQ(schema["$schema"].GetString(), "https://json-schema.org/draft/2020-12/schema");
    EXPECT_STREQ(schema["type"].GetString(), "object");
    ASSERT_TRUE(schema["properties"].IsObject());
    rapidjson::SizeType declared = 0;
    OperationCatalog::instance().forEachParameter(
        name, [](const ParameterDescriptor&, void* count) { ++*static_cast<rapidjson::SizeType*>(count); }, &declared);
    EXPECT_EQ(schema["properties"].MemberCount(), declared);
    for (const auto& property : schema["properties"].GetObject()) {
        EXPECT_TRUE(property.value.IsObject() && property.value.HasMember("type")) << property.name.GetString();
    }
    ASSERT_TRUE(schema["required"].IsArray());
    for (const auto& required : schema["required"].GetArray()) {
        ASSERT_TRUE(required.IsString());
        EXPECT_TRUE(schema["properties"].HasMember(required.GetString())) << required.GetString();
    }
    ASSERT_TRUE(schema["additionalProperties"].IsBool());
    EXPECT_FALSE(schema["additionalProperties"].GetBool());
}

} // namespace slideio::processor::testing_support
