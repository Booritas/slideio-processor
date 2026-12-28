// Requirements: UR-ALG-9
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <slideio/processor/core/error.hpp>

#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace slideio::processor {
namespace {

std::string jsonOf(const ParameterDescriptor& descriptor) {
    const int32_t length = descriptor.toJson(nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    descriptor.toJson(json.data(), length + 1);
    json.resize(static_cast<size_t>(length));
    return json;
}

template <typename Call>
void expectRefusal(Call call, const char* name) {
    try {
        call();
        ADD_FAILURE() << "no refusal for " << name;
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find(name), std::string::npos) << e.what();
    }
}

const char* const kMethods[] = {"Otsu", "Triangle"};

TEST(ParameterDescriptor, RealWithRangeDefaultAndUnitToJson) {
    ParameterDescriptor sigma = ParameterDescriptor::real("sigma");
    sigma.description("Blur width.").unit("px").minimum(0, true).maximum(50).defaultReal(1.5);

    EXPECT_STREQ(sigma.name(), "sigma");
    EXPECT_EQ(sigma.type(), ParameterType::Double);
    EXPECT_STREQ(sigma.description(), "Blur width.");
    EXPECT_STREQ(sigma.unit(), "px");
    EXPECT_FALSE(sigma.isRequired());
    EXPECT_TRUE(sigma.hasDefault());
    EXPECT_STREQ(sigma.defaultJson(), "1.5");
    EXPECT_TRUE(sigma.hasMinimum());
    EXPECT_EQ(sigma.minimum(), 0.0);
    EXPECT_TRUE(sigma.minimumExclusive());
    EXPECT_TRUE(sigma.hasMaximum());
    EXPECT_EQ(sigma.maximum(), 50.0);
    EXPECT_FALSE(sigma.maximumExclusive());
    EXPECT_EQ(sigma.enumCount(), 0);
    EXPECT_EQ(jsonOf(sigma), R"({"type":"number","default":1.5,"exclusiveMinimum":0.0,"maximum":50.0,)"
                             R"("description":"Blur width.","x-unit":"px"})");
}

TEST(ParameterDescriptor, IntegerNumbersAreWrittenAsIntegers) {
    ParameterDescriptor size = ParameterDescriptor::integer("kernelSize");
    size.defaultInt(3).minimum(1).maximum(31, true);
    EXPECT_EQ(size.type(), ParameterType::Int);
    EXPECT_STREQ(size.defaultJson(), "3");
    EXPECT_EQ(jsonOf(size), R"({"type":"integer","default":3,"minimum":1,"exclusiveMaximum":31})");
}

TEST(ParameterDescriptor, OtherTypesToJson) {
    ParameterDescriptor flag = ParameterDescriptor::boolean("clip");
    flag.defaultBool(true);
    EXPECT_EQ(flag.type(), ParameterType::Bool);
    EXPECT_STREQ(flag.defaultJson(), "true");
    EXPECT_EQ(jsonOf(flag), R"({"type":"boolean","default":true})");

    ParameterDescriptor prefix = ParameterDescriptor::text("prefix");
    prefix.defaultText("");
    EXPECT_EQ(prefix.type(), ParameterType::String);
    EXPECT_EQ(jsonOf(prefix), R"({"type":"string","default":""})");

    const double values[] = {1.0, 2.5};
    ParameterDescriptor weights = ParameterDescriptor::realArray("weights");
    weights.defaultRealArray(values, 2);
    EXPECT_EQ(weights.type(), ParameterType::DoubleArray);
    EXPECT_STREQ(weights.defaultJson(), "[1.0,2.5]");
    EXPECT_EQ(jsonOf(weights), R"({"type":"array","items":{"type":"number"},"default":[1.0,2.5]})");
}

TEST(ParameterDescriptor, StringArrayToJson) {
    ParameterDescriptor classes = ParameterDescriptor::stringArray("classes");
    classes.required();
    EXPECT_EQ(classes.type(), ParameterType::StringArray);
    EXPECT_EQ(jsonOf(classes), R"({"type":"array","items":{"type":"string"}})");
    expectRefusal([] { ParameterDescriptor::stringArray("classes").defaultText("a"); }, "'classes'");
    expectRefusal([] { ParameterDescriptor::stringArray("classes").defaultRealArray(nullptr, 0); }, "'classes'");
    expectRefusal([] { ParameterDescriptor::stringArray("classes").minimum(0); }, "'classes'");
    expectRefusal([] { ParameterDescriptor::stringArray(""); }, "stringArray");
}

TEST(ParameterDescriptor, EnumToJsonListsSpellingsAndDefault) {
    ParameterDescriptor method = ParameterDescriptor::enumeration("method", kMethods, 2);
    method.defaultText("Otsu");
    EXPECT_EQ(method.type(), ParameterType::Enum);
    ASSERT_EQ(method.enumCount(), 2);
    EXPECT_STREQ(method.enumAt(0), "Otsu");
    EXPECT_STREQ(method.enumAt(1), "Triangle");
    EXPECT_THROW(method.enumAt(-1), InvalidArgumentError);
    EXPECT_THROW(method.enumAt(2), InvalidArgumentError);
    EXPECT_STREQ(method.defaultJson(), "\"Otsu\"");
    EXPECT_EQ(jsonOf(method), R"({"type":"string","enum":["Otsu","Triangle"],"default":"Otsu"})");
}

TEST(ParameterDescriptor, BindingKindsAreStringsWithXKind) {
    const ParameterDescriptor selection = ParameterDescriptor::measurementSelection("measurements");
    const ParameterDescriptor layer = ParameterDescriptor::layerBinding("nuclei");
    const ParameterDescriptor raster = ParameterDescriptor::rasterBinding("auxiliaryName");
    EXPECT_EQ(selection.type(), ParameterType::MeasurementSelection);
    EXPECT_EQ(layer.type(), ParameterType::LayerBinding);
    EXPECT_EQ(raster.type(), ParameterType::RasterBinding);
    EXPECT_EQ(jsonOf(selection), R"({"type":"string","x-kind":"measurementSelection"})");
    EXPECT_EQ(jsonOf(layer), R"({"type":"string","x-kind":"layerBinding"})");
    EXPECT_EQ(jsonOf(raster), R"({"type":"string","x-kind":"rasterBinding"})");
}

TEST(ParameterDescriptor, RequiredHasNoDefaultAndDefaultJsonIsEmpty) {
    ParameterDescriptor nuclei = ParameterDescriptor::layerBinding("nuclei");
    nuclei.required();
    EXPECT_TRUE(nuclei.isRequired());
    EXPECT_FALSE(nuclei.hasDefault());
    EXPECT_STREQ(nuclei.defaultJson(), "");
    EXPECT_STREQ(nuclei.description(), "");
    EXPECT_STREQ(nuclei.unit(), "");
    EXPECT_FALSE(nuclei.hasMinimum());
    EXPECT_FALSE(nuclei.hasMaximum());
    // "required" belongs to the enclosing object schema, not to the property.
    EXPECT_EQ(jsonOf(nuclei), R"({"type":"string","x-kind":"layerBinding"})");
}

TEST(ParameterDescriptor, BuilderRefusalsNameTheParameter) {
    // A default outside the range, whichever is set first.
    expectRefusal([] { ParameterDescriptor::real("sigma").minimum(0).defaultReal(-1); }, "'sigma'");
    expectRefusal([] { ParameterDescriptor::real("sigma").defaultReal(-1).minimum(0); }, "'sigma'");
    expectRefusal([] { ParameterDescriptor::integer("size").maximum(9).defaultInt(10); }, "'size'");
    expectRefusal([] { ParameterDescriptor::integer("size").defaultInt(10).maximum(9); }, "'size'");
    expectRefusal([] { ParameterDescriptor::real("sigma").minimum(0, true).defaultReal(0); }, "'sigma'");
    expectRefusal([] { ParameterDescriptor::real("sigma").maximum(1, true).defaultReal(1); }, "'sigma'");
    EXPECT_NO_THROW(ParameterDescriptor::real("sigma").minimum(0).maximum(1).defaultReal(0).defaultReal(1));

    // An enum default not among the spellings.
    expectRefusal([] { ParameterDescriptor::enumeration("method", kMethods, 2).defaultText("otsu"); },
                  "'method'");

    // A default of the wrong type.
    const double one = 1.0;
    expectRefusal([] { ParameterDescriptor::real("p").defaultInt(1); }, "'p'");
    expectRefusal([] { ParameterDescriptor::integer("p").defaultReal(1.0); }, "'p'");
    expectRefusal([] { ParameterDescriptor::integer("p").defaultBool(true); }, "'p'");
    expectRefusal([] { ParameterDescriptor::boolean("p").defaultText("true"); }, "'p'");
    expectRefusal([&] { ParameterDescriptor::text("p").defaultRealArray(&one, 1); }, "'p'");

    // required() together with a default.
    expectRefusal([] { ParameterDescriptor::integer("size").defaultInt(1).required(); }, "'size'");
    expectRefusal([] { ParameterDescriptor::integer("size").required().defaultInt(1); }, "'size'");

    // A null or empty name, a null spelling or no spellings.
    expectRefusal([] { ParameterDescriptor::integer(nullptr); }, "integer");
    expectRefusal([] { ParameterDescriptor::real(""); }, "real");
    const char* const withNull[] = {"Otsu", nullptr};
    expectRefusal([&] { ParameterDescriptor::enumeration("method", withNull, 2); }, "'method'");
    expectRefusal([] { ParameterDescriptor::enumeration("method", nullptr, 2); }, "'method'");
    expectRefusal([] { ParameterDescriptor::enumeration("method", kMethods, 0); }, "'method'");

    // What JSON cannot hold or the schema would ignore.
    const double infinity = std::numeric_limits<double>::infinity();
    expectRefusal([&] { ParameterDescriptor::real("p").defaultReal(infinity); }, "'p'");
    expectRefusal([&] { ParameterDescriptor::real("p").minimum(-infinity); }, "'p'");
    expectRefusal([&] { ParameterDescriptor::real("p").maximum(infinity); }, "'p'");
    expectRefusal([&] { ParameterDescriptor::realArray("p").defaultRealArray(&infinity, 1); }, "'p'");
    expectRefusal([] { ParameterDescriptor::realArray("p").defaultRealArray(nullptr, 1); }, "'p'");
    expectRefusal([&] { ParameterDescriptor::realArray("p").defaultRealArray(&one, -1); }, "'p'");
    expectRefusal([] { ParameterDescriptor::text("p").minimum(0); }, "'p'");
    expectRefusal([] { ParameterDescriptor::boolean("p").maximum(1); }, "'p'");

    // A refused call leaves the descriptor as it was.
    ParameterDescriptor sigma = ParameterDescriptor::real("sigma");
    sigma.defaultReal(2).minimum(0);
    EXPECT_THROW(sigma.defaultReal(-1), InvalidArgumentError);
    EXPECT_THROW(sigma.minimum(3), InvalidArgumentError);
    EXPECT_STREQ(sigma.defaultJson(), "2.0");
    EXPECT_EQ(sigma.minimum(), 0.0);
}

TEST(ParameterDescriptor, CopyMoveAndFillCallerBufferConvention) {
    ParameterDescriptor original = ParameterDescriptor::integer("size");
    original.defaultInt(3);
    ParameterDescriptor copy(original);
    copy.defaultInt(5);
    EXPECT_STREQ(original.defaultJson(), "3");
    EXPECT_STREQ(copy.defaultJson(), "5");

    ParameterDescriptor assigned = ParameterDescriptor::boolean("other");
    assigned = original;
    EXPECT_STREQ(assigned.name(), "size");

    ParameterDescriptor moved(std::move(copy));
    EXPECT_STREQ(moved.defaultJson(), "5");
    EXPECT_STREQ(copy.name(), "");
    EXPECT_THROW(copy.defaultInt(1), InvalidArgumentError);
    copy = std::move(moved);
    EXPECT_STREQ(copy.defaultJson(), "5");

    const std::string expected = R"({"type":"integer","default":3})";
    const int32_t length = static_cast<int32_t>(expected.size());
    EXPECT_EQ(original.toJson(nullptr, 0), length);
    char buffer[64];
    std::memset(buffer, 'x', sizeof(buffer));
    EXPECT_EQ(original.toJson(buffer, 0), length);
    EXPECT_EQ(buffer[0], 'x');
    EXPECT_EQ(original.toJson(buffer, 8), length);
    EXPECT_STREQ(buffer, expected.substr(0, 7).c_str());
    EXPECT_EQ(buffer[8], 'x');
    EXPECT_EQ(original.toJson(buffer, sizeof(buffer)), length);
    EXPECT_EQ(std::string(buffer), expected);
}

} // namespace
} // namespace slideio::processor
