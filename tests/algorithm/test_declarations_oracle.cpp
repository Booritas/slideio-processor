// Requirements: UR-ALG-9
//
// The oracle of the parameter declarations: a built-in operation or object rule declares
// exactly the keys its parser reads, with the parser's own defaults. The parser is observed through
// the recording seam on detail::BagReader.
//
// A key the parser reads only after BagReader::contains() finds it counts as read. Its
// default is not checked: the getter's fallback is never used, so it says nothing.
#include <slideio/processor/algorithm/registry.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <algorithm/detail/bag.hpp>
#include <algorithm/detail/bag_recorder_testing.hpp>
#include <algorithm/support/builtin_names.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

std::string parametersJson(const Operation& operation) {
    const OperationParameters& parameters = operation.parameters();
    const int32_t length = parameters.toJson(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    parameters.toJson(text.data(), length + 1);
    text.pop_back();
    return text;
}

// What the oracle checks: the declarations of an operation or an object rule, and its parser.
struct Subject {
    std::string name;
    std::string description;
    std::vector<ParameterDescriptor> parameters;
    // Creates it and returns its parameters as JSON; empty for a rule, which reports none.
    std::function<std::string(const OperationParameters&)> create;
};

// The description of an operation or an object rule; OperationCatalog::description() takes operations only.
std::string describedText(const std::string& name) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const int32_t length = catalog.describe(name.c_str(), nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    catalog.describe(name.c_str(), json.data(), length + 1);
    rapidjson::Document document;
    document.Parse(json.c_str());
    return document["description"].GetString();
}

Subject builtinSubject(const std::string& name) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    Subject subject;
    subject.name = name;
    subject.description = describedText(name);
    catalog.forEachParameter(
        name.c_str(),
        [](const ParameterDescriptor& parameter, void* parameters) {
            static_cast<std::vector<ParameterDescriptor>*>(parameters)->push_back(parameter);
        },
        &subject.parameters);
    if (catalog.isRule(name.c_str())) {
        subject.create = [name](const OperationParameters& bag) {
            OperationCatalog::instance().createRule(name.c_str(), bag);
            return std::string();
        };
    } else {
        subject.create = [name](const OperationParameters& bag) {
            return parametersJson(*OperationCatalog::instance().create(name.c_str(), bag));
        };
    }
    return subject;
}

// The built-in operations, then the built-in object rules.
std::vector<std::string> builtinAndRuleNames() {
    std::vector<std::string> names = ts::builtinNames();
    for (const std::string& name : ts::builtinRuleNames()) {
        names.push_back(name);
    }
    return names;
}

// Records the reads of this thread into a sink for the life of the object.
class Recording {
public:
    explicit Recording(std::vector<detail::BagRead>& sink) { detail::setBagRecorderForTesting(&sink); }
    ~Recording() { detail::setBagRecorderForTesting(nullptr); }
    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;
};

struct Creation {
    std::vector<detail::BagRead> reads;
    bool created = false; // false when the parser refused the bag
    std::string parameters; // what Subject::create returned
    std::string refusal;
};

Creation createRecorded(const Subject& subject, const OperationParameters& bag) {
    Creation creation;
    const Recording recording(creation.reads);
    try {
        creation.parameters = subject.create(bag);
        creation.created = true;
    } catch (const InvalidArgumentError& e) {
        creation.refusal = e.what();
    }
    return creation;
}

// Gives @p bag a value for a key of an object rule whose parser checks its values against each
// other, so that they are accepted together. False for any other key.
bool setRulePlaceholder(OperationParameters& bag, const std::string& rule, const std::string& key) {
    if (rule == "object.score" && key == "bins") {
        bag.setInt("bins", 2);
        return true;
    }
    if (rule != "object.threshold_classes") {
        return false;
    }
    if (key == "cutoffs") {
        const double cutoffs[] = {0.5};
        bag.setDoubleArray("cutoffs", cutoffs, 1);
    } else if (key == "classes") {
        const char* const classes[] = {"low", "high"};
        bag.setStringArray("classes", classes, 2);
    } else if (key == "missing") {
        bag.setString("missing", "low");
    } else {
        return false;
    }
    return true;
}

// Gives @p bag some value of the parameter's type, one @p subject's parser accepts.
void setPlaceholder(OperationParameters& bag, const Subject& subject, const ParameterDescriptor& parameter) {
    const char* key = parameter.name();
    if (setRulePlaceholder(bag, subject.name, key)) {
        return;
    }
    switch (parameter.type()) {
    case ParameterType::Int:
        bag.setInt(key, 1);
        break;
    case ParameterType::Double:
        bag.setDouble(key, 1.0);
        break;
    case ParameterType::Bool:
        bag.setBool(key, true);
        break;
    case ParameterType::Enum:
        bag.setString(key, parameter.enumAt(0));
        break;
    case ParameterType::DoubleArray: {
        // Three stain vectors, so that the name of the third stain is read too.
        const double identity[9] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
        bag.setDoubleArray(key, identity, 9);
        break;
    }
    case ParameterType::StringArray: {
        const char* const names[] = {"x"};
        bag.setStringArray(key, names, 1);
        break;
    }
    case ParameterType::MeasurementSelection:
        bag.setString(key, "Area");
        break;
    case ParameterType::String:
    case ParameterType::LayerBinding:
    case ParameterType::RasterBinding:
        bag.setString(key, "x");
        break;
    }
}

// Gives @p bag the parameter's declared default.
void setDefault(OperationParameters& bag, const ParameterDescriptor& parameter) {
    const char* key = parameter.name();
    rapidjson::Document value;
    value.Parse(parameter.defaultJson());
    switch (parameter.type()) {
    case ParameterType::Int:
        bag.setInt(key, value.GetInt64());
        break;
    case ParameterType::Double:
        bag.setDouble(key, value.GetDouble());
        break;
    case ParameterType::Bool:
        bag.setBool(key, value.GetBool());
        break;
    case ParameterType::DoubleArray: {
        std::vector<double> elements;
        for (const rapidjson::Value& element : value.GetArray()) {
            elements.push_back(element.GetDouble());
        }
        bag.setDoubleArray(key, elements.data(), static_cast<int32_t>(elements.size()));
        break;
    }
    case ParameterType::StringArray: {
        std::vector<const char*> elements;
        for (const rapidjson::Value& element : value.GetArray()) {
            elements.push_back(element.GetString());
        }
        bag.setStringArray(key, elements.data(), static_cast<int32_t>(elements.size()));
        break;
    }
    case ParameterType::String:
    case ParameterType::Enum:
    case ParameterType::MeasurementSelection:
    case ParameterType::LayerBinding:
    case ParameterType::RasterBinding:
        bag.setString(key, value.GetString());
        break;
    }
}

// The bag of an operation with every default: only the required keys are given.
// @p omitted, when not empty, is left out.
OperationParameters requiredOnly(const Subject& subject, const std::string& omitted = std::string()) {
    OperationParameters bag;
    for (const ParameterDescriptor& parameter : subject.parameters) {
        if (parameter.isRequired() && omitted != parameter.name()) {
            setPlaceholder(bag, subject, parameter);
        }
    }
    return bag;
}

bool equalJson(const std::string& a, const std::string& b) {
    rapidjson::Document left;
    rapidjson::Document right;
    left.Parse(a.c_str(), a.size());
    right.Parse(b.c_str(), b.size());
    return !left.HasParseError() && !right.HasParseError() && left == right;
}

// Whether the parser, in @p creation, passed the key to a getter, not only to contains().
bool readByGetter(const Creation& creation, const std::string& key) {
    return std::any_of(creation.reads.begin(), creation.reads.end(), [&key](const detail::BagRead& read) {
        return read.key == key && !read.fallbackJson.empty();
    });
}

// Whether the parser, in @p creation, passed the key to contains() and to no getter.
bool onlyPresenceChecked(const Creation& creation, const std::string& key) {
    return !readByGetter(creation, key) &&
           std::any_of(creation.reads.begin(), creation.reads.end(),
                       [&key](const detail::BagRead& read) { return read.key == key; });
}

// The keys @p subject's parser reads, each with the fallback of its first getter, or
// empty when only contains() was asked for it: created from the defaults, then once per spelling of each enum and once with each other
// optional parameter given. The parser may refuse such a bag, for a value that needs
// another beside it; what it read before that counts.
std::map<std::string, std::string> keysRead(const Subject& subject, const Creation& fromDefaults) {
    std::map<std::string, std::string> keys;
    const auto add = [&keys](const Creation& creation) {
        for (const detail::BagRead& read : creation.reads) {
            std::string& fallbackJson = keys[read.key];
            if (fallbackJson.empty()) {
                fallbackJson = read.fallbackJson;
            }
        }
    };
    add(fromDefaults);
    for (const ParameterDescriptor& parameter : subject.parameters) {
        OperationParameters bag = requiredOnly(subject);
        if (parameter.type() == ParameterType::Enum) {
            for (int32_t i = 0; i < parameter.enumCount(); ++i) {
                bag.setString(parameter.name(), parameter.enumAt(i));
                add(createRecorded(subject, bag));
            }
        } else if (!parameter.isRequired()) {
            setPlaceholder(bag, subject, parameter);
            add(createRecorded(subject, bag));
        }
    }
    return keys;
}

// How the declared default of an optional parameter differs from the parser's, or empty.
std::string defaultMismatch(const Subject& subject, const ParameterDescriptor& parameter,
                            const std::string& fallbackJson, const Creation& fromDefaults) {
    const std::string key = parameter.name();
    if (onlyPresenceChecked(fromDefaults, key)) {
        return std::string();
    }
    if (fallbackJson != "null") {
        if (parameter.hasDefault()) {
            return equalJson(fallbackJson, parameter.defaultJson())
                       ? std::string()
                       : key + " declares " + parameter.defaultJson() + ", the parser falls back to " + fallbackJson;
        }
        // Without a declared default the key must be one the parser reads only beside another.
        return readByGetter(fromDefaults, key)
                   ? key + " declares no default, the parser falls back to " + fallbackJson
                   : std::string();
    }
    if (!parameter.hasDefault() || !fromDefaults.created) {
        return std::string();
    }
    // The parser reads this key without a fallback and takes the default from elsewhere:
    // giving the declared default must then make the same operation as leaving it out.
    OperationParameters bag = requiredOnly(subject);
    setDefault(bag, parameter);
    const Creation given = createRecorded(subject, bag);
    if (!given.created) {
        return key + " declares " + parameter.defaultJson() + ", which the parser refuses";
    }
    return equalJson(given.parameters, fromDefaults.parameters)
               ? std::string()
               : key + " declares " + parameter.defaultJson() + ", which makes another operation than leaving it out";
}

std::string joined(const std::vector<std::string>& items, const char* separator) {
    std::string text;
    for (const std::string& item : items) {
        text += (text.empty() ? "" : separator) + item;
    }
    return text;
}

// One line saying how @p subject's declarations differ from its parser; empty when they agree.
std::string disagreement(const Subject& subject) {
    const Creation fromDefaults = createRecorded(subject, requiredOnly(subject));
    const std::map<std::string, std::string> read = keysRead(subject, fromDefaults);

    std::set<std::string> declared;
    std::vector<std::string> unread;
    std::vector<std::string> defaults;
    for (const ParameterDescriptor& parameter : subject.parameters) {
        declared.insert(parameter.name());
        const auto found = read.find(parameter.name());
        if (found == read.end()) {
            unread.emplace_back(parameter.name());
        } else if (!parameter.isRequired()) {
            const std::string mismatch = defaultMismatch(subject, parameter, found->second, fromDefaults);
            if (!mismatch.empty()) {
                defaults.push_back(mismatch);
            }
        }
    }
    std::vector<std::string> undeclared;
    for (const auto& [key, fallbackJson] : read) {
        if (declared.count(key) == 0) {
            undeclared.push_back(fallbackJson.empty() ? key + " (only when given)" : key + "=" + fallbackJson);
        }
    }

    std::vector<std::string> problems;
    if (!undeclared.empty()) {
        problems.push_back("read but undeclared: " + joined(undeclared, ", "));
    }
    if (!unread.empty()) {
        problems.push_back("declared but unread: " + joined(unread, ", "));
    }
    if (!defaults.empty()) {
        problems.push_back("defaults differ: " + joined(defaults, ", "));
    }
    if (!fromDefaults.created) {
        problems.push_back("refused with its defaults: " + fromDefaults.refusal);
    }
    if (subject.description.empty()) {
        problems.emplace_back("no description");
    }
    if (problems.empty()) {
        return std::string();
    }
    return subject.name + ": declared " + std::to_string(declared.size()) + ", read " + std::to_string(read.size()) +
           "; " + joined(problems, "; ");
}

} // namespace

TEST(DeclarationsOracle, EveryBuiltinDeclaresWhatItReads) {
    registerBuiltinOperations();
    const std::vector<std::string> names = ts::builtinNames();
    ASSERT_FALSE(names.empty());
    std::vector<std::string> lines;
    for (const std::string& name : names) {
        const std::string line = disagreement(builtinSubject(name));
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    EXPECT_TRUE(lines.empty()) << lines.size() << " of " << names.size()
                               << " built-in operations differ from their declarations:\n"
                               << joined(lines, "\n");
}

// The rules register when the engine library is loaded, which linking it already did.
TEST(DeclarationsOracle, EveryBuiltinRuleDeclaresWhatItReads) {
    const std::vector<std::string> names = ts::builtinRuleNames();
    ASSERT_FALSE(names.empty());
    std::vector<std::string> lines;
    for (const std::string& name : names) {
        const std::string line = disagreement(builtinSubject(name));
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    EXPECT_TRUE(lines.empty()) << lines.size() << " of " << names.size()
                               << " built-in object rules differ from their declarations:\n"
                               << joined(lines, "\n");
}

TEST(DeclarationsOracle, RequiredKeysAreRefusedWhenAbsent) {
    registerBuiltinOperations();
    int32_t checked = 0;
    for (const std::string& name : builtinAndRuleNames()) {
        const Subject subject = builtinSubject(name);
        for (const ParameterDescriptor& parameter : subject.parameters) {
            if (!parameter.isRequired()) {
                continue;
            }
            ++checked;
            const Creation without = createRecorded(subject, requiredOnly(subject, parameter.name()));
            EXPECT_FALSE(without.created) << name << " accepts a bag without " << parameter.name();
            EXPECT_NE(without.refusal.find(parameter.name()), std::string::npos)
                << name << " without " << parameter.name() << ": " << without.refusal;
        }
    }
    EXPECT_GT(checked, 0) << "no built-in declares a required parameter; segment.expand_cells has three";
}

// A client may send every declared default, so the parser must accept them all together.
TEST(DeclarationsOracle, FilledDefaultsAreAccepted) {
    registerBuiltinOperations();
    int32_t checked = 0;
    for (const std::string& name : builtinAndRuleNames()) {
        const Subject subject = builtinSubject(name);
        ++checked;
        OperationParameters bag = requiredOnly(subject);
        for (const ParameterDescriptor& parameter : subject.parameters) {
            if (parameter.hasDefault()) {
                setDefault(bag, parameter);
            }
        }
        const Creation filled = createRecorded(subject, bag);
        EXPECT_TRUE(filled.created) << name << " refuses its declared defaults: " << filled.refusal;
    }
    EXPECT_GT(checked, 0) << "no built-in declares a parameter";
}

TEST(DeclarationsOracle, OracleUnionsKeysOverEnumValues) {
    // Made here: creating it inside the parser would record its own reads.
    const OperationPtr operation =
        OperationCatalog::instance().create("pixel.gaussian_blur", OperationParameters());
    static const char* const kSpellings[] = {"Plain", "Banded"};
    Subject subject;
    subject.name = "test.conditional";
    subject.description = "Reads two keys conditionally.";
    subject.create = [operation](const OperationParameters& parameters) {
        detail::BagReader bag("test.conditional", parameters);
        if (bag.getEnum<int32_t>("mode", 0, kSpellings, 2) == 1) {
            bag.getInt("bands", 3);
        }
        if (bag.contains("limit")) {
            bag.getDouble("limit", 0.0);
        }
        bag.finish();
        return parametersJson(*operation);
    };
    subject.parameters = {ParameterDescriptor::enumeration("mode", kSpellings, 2).defaultText("Plain")};
    EXPECT_EQ(disagreement(subject), "test.conditional: declared 1, read 3; "
                                     "read but undeclared: bands=3, limit (only when given)");

    subject.parameters.push_back(ParameterDescriptor::integer("bands").defaultInt(4));
    EXPECT_EQ(disagreement(subject), "test.conditional: declared 2, read 3; "
                                     "read but undeclared: limit (only when given); "
                                     "defaults differ: bands declares 4, the parser falls back to 3");

    subject.parameters.back() = ParameterDescriptor::integer("bands").defaultInt(3);
    subject.parameters.push_back(ParameterDescriptor::real("limit"));
    EXPECT_EQ(disagreement(subject), "");
    // The getter's fallback, 0.0, is never used: the declared default is not held to it.
    subject.parameters.back() = ParameterDescriptor::real("limit").defaultReal(5.0);
    EXPECT_EQ(disagreement(subject), "");

    subject.parameters.push_back(ParameterDescriptor::boolean("absent").defaultBool(true));
    EXPECT_EQ(disagreement(subject), "test.conditional: declared 4, read 3; declared but unread: absent");
}

TEST(DeclarationsOracle, RecorderKeepsEachGettersKeyAndFallback) {
    OperationParameters parameters;
    parameters.setString("mode", "B").setInt("count", 7);
    static const char* const kSpellings[] = {"A", "B"};
    std::vector<detail::BagRead> reads;
    detail::BagReader bag("test.recorder", parameters);
    {
        const Recording recording(reads);
        std::vector<double> values;
        bag.getInt("count", 3);
        bag.getDouble("sigma", 1.5);
        bag.getBool("on", true);
        bag.getString("text", "a\"b");
        bag.getString("none", nullptr);
        bag.getDoubleArray("array", values);
        std::vector<std::string> names;
        bag.getStringArray("names", names);
        bag.getEnum<int32_t>("mode", 0, kSpellings, 2);
    }
    bag.getInt("afterwards", 0);

    const std::vector<std::vector<std::string>> expected = {{"count", "3"},       {"sigma", "1.5"}, {"on", "true"},
                                                            {"text", "\"a\\\"b\""}, {"none", "null"}, {"array", "null"},
                                                            {"names", "null"}, {"mode", "\"A\""}};
    ASSERT_EQ(reads.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(reads[i].key, expected[i][0]);
        EXPECT_EQ(reads[i].fallbackJson, expected[i][1]) << reads[i].key;
    }
}

TEST(BagReader, StringAndDoubleArraysAreNotEachOther) {
    const char* const names[] = {"a", ""};
    const double numbers[] = {1.0};
    OperationParameters parameters;
    parameters.setStringArray("names", names, 2)
        .setStringArray("noNames", nullptr, 0)
        .setDoubleArray("numbers", numbers, 1)
        .setDoubleArray("noNumbers", nullptr, 0)
        .setString("text", "a");
    detail::BagReader bag("test.arrays", parameters);

    std::vector<std::string> strings = {"untouched"};
    EXPECT_FALSE(bag.getStringArray("absent", strings));
    EXPECT_EQ(strings, std::vector<std::string>{"untouched"});
    ASSERT_TRUE(bag.getStringArray("names", strings));
    EXPECT_EQ(strings, (std::vector<std::string>{"a", ""}));
    // An empty array has no element type: a recorded "[]" replays as either.
    ASSERT_TRUE(bag.getStringArray("noNumbers", strings));
    EXPECT_TRUE(strings.empty());
    std::vector<double> doubles = {7.0};
    ASSERT_TRUE(bag.getDoubleArray("noNames", doubles));
    EXPECT_TRUE(doubles.empty());

    const auto refused = [](const auto& read, const char* key) {
        try {
            read();
            ADD_FAILURE() << "no refusal for " << key;
        } catch (const InvalidArgumentError& e) {
            EXPECT_NE(std::string(e.what()).find(std::string("'") + key + "'"), std::string::npos) << e.what();
        }
    };
    refused([&] { bag.getStringArray("numbers", strings); }, "numbers");
    refused([&] { bag.getStringArray("text", strings); }, "text");
    refused([&] { bag.getDoubleArray("names", doubles); }, "names");
}

TEST(DeclarationsOracle, RecorderKeepsPresenceChecksApartFromFallbacks) {
    OperationParameters parameters;
    parameters.setInt("given", 7);
    std::vector<detail::BagRead> reads;
    detail::BagReader bag("test.recorder", parameters);
    {
        const Recording recording(reads);
        EXPECT_TRUE(bag.contains("given"));
        bag.getInt("given", 3);
        EXPECT_FALSE(bag.contains("absent"));
    }
    ASSERT_EQ(reads.size(), 3u);
    EXPECT_EQ(reads[0].key, "given");
    EXPECT_EQ(reads[0].fallbackJson, "");
    EXPECT_EQ(reads[1].key, "given");
    EXPECT_EQ(reads[1].fallbackJson, "3");
    EXPECT_EQ(reads[2].key, "absent");
    EXPECT_EQ(reads[2].fallbackJson, "");
}
