// Requirements: UR-EXT-5, UR-IMG-12, UR-ALG-4, UR-ALG-6, UR-ALG-8, UR-ALG-9, UR-STG-4, UR-SEG-11, UR-SEG-12, UR-SEG-14, UR-PIX-10, UR-PIX-11, UR-PIX-12
#include <slideio/processor/algorithm/registry.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/backend.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>

#include <algorithm/detail/builtin_factory.hpp>

#include <algorithm/support/builtin_names.hpp>
#include <pipeline/test_support/operation_conformance.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;
using ts::builtinNames;
using ts::isBuiltinName;

namespace {

std::vector<std::string> splitCsv(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream stream(line);
    std::string cell;
    while (std::getline(stream, cell, ',')) {
        cells.push_back(cell);
    }
    return cells;
}

// The parameters a built-in is created with for the catalog-wide checks: none,
// except for an operation with a parameter that has no usable default.
// segment.refine_objects needs the binding of its raw objects; without
// derived-from edges, validation does not ask for the binding's layer.
// segment.expand_cells needs its nucleus binding and both sizes, and
// pixel.from_auxiliary its binding and output type; pixel.math its operation;
// measure.intensity, measure.texture and measure.spots the binding of the objects
// they measure.
OperationParameters parametersFor(const std::string& name) {
    OperationParameters parameters;
    if (name == "segment.refine_objects") {
        parameters.setString("auxiliaryName", "raw").setBool("derivedFromEdges", false);
    }
    if (name == "segment.expand_cells") {
        parameters.setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);
    }
    if (name == "pixel.from_auxiliary") {
        parameters.setString("auxiliaryName", "raster").setString("outputType", "Float32");
    }
    if (name == "pixel.math") {
        parameters.setString("operation", "Add");
    }
    if (name == "measure.intensity" || name == "measure.texture" || name == "measure.spots") {
        parameters.setString("objects", "objects");
    }
    return parameters;
}

// Whether a one-operation pipeline over a 3-channel synthetic scene of @p type
// validates; an operation producing objects gets one bound layer to write to.
bool pipelineValidates(const char* name, DataType type) {
    const auto slideioType = static_cast<slideio::DataType>(dataTypeToSlideio(type));
    auto scene = ts::makeSyntheticScene({{16, 16, 0, 0}}, {slideioType, slideioType, slideioType},
                                        [](int, int64_t, int64_t) { return 0.0; });
    PipelineSpec spec;
    spec.operation(name, parametersFor(name));
    const OperationCatalog& catalog = OperationCatalog::instance();
    // A per-channel object producer and pixel.texture take exactly one channel; the others take all three.
    if ((catalog.producesObjects(name) && catalog.arity(name) == ChannelArity::PerChannel) ||
        std::strcmp(name, "pixel.texture") == 0) {
        spec.channels(ChannelSelection::single(0));
    }
    const Configuration config = ConfigurationBuilder().tileSize(16, 16).tileSizeFromSlide(false).workerCount(1).build();
    try {
        Pipeline pipeline(scene, config, spec);
        if (catalog.producesObjects(name)) {
            pipeline.bindLayer("objects", LayerId(1));
        }
        pipeline.validate();
        return true;
    } catch (const ProcessorError&) {
        return false;
    }
}

} // namespace

TEST(Registry, RegisteredAtLoad) {
    for (const char* name :
         {"pixel.threshold_fixed", "pixel.convert_type", "pixel.from_auxiliary", "pixel.math", "pixel.rescale",
          "pixel.colour_convert", "pixel.stain_deconvolution",
          "pixel.threshold_otsu", "pixel.threshold_percentile", "pixel.threshold_multi_otsu",
          "pixel.threshold_adaptive",
          "pixel.gaussian_blur", "pixel.median_blur",
          "pixel.sobel", "pixel.scharr", "pixel.laplacian", "pixel.blob_response",
          "pixel.canny", "pixel.texture", "pixel.bilateral_filter",
          "pixel.morph_erode", "pixel.morph_dilate", "pixel.morph_open", "pixel.morph_close",
          "pixel.distance_transform", "pixel.distance_weight", "pixel.fill_holes", "pixel.remove_large_objects",
          "segment.connected_components", "segment.contours", "segment.local_maxima", "segment.watershed",
          "segment.multiresolution",
          "segment.tissue_detect", "segment.refine_objects", "segment.expand_cells",
          "measure.intensity", "measure.texture", "measure.spots"}) {
        EXPECT_TRUE(OperationCatalog::instance().isRegistered(name)) << name;
    }
}

TEST(Registry, IdempotentAndThreadSafe) {
    const int32_t before = OperationCatalog::instance().count();
    std::atomic<int32_t> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&failures] {
            for (int i = 0; i < 100; ++i) {
                try {
                    registerBuiltinOperations();
                    registerPixelOperations();
                    registerSegmentationOperations();
                    registerMeasurementOperations();
                } catch (...) {
                    ++failures;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(OperationCatalog::instance().count(), before);
}

TEST(Registry, EveryBuiltinIsConformant) {
    const std::vector<std::string> names = builtinNames();
    ASSERT_FALSE(names.empty());
    const OperationCatalog& catalog = OperationCatalog::instance();
    for (const std::string& name : names) {
        ts::expectConformant(name.c_str(), parametersFor(name));
        EXPECT_GT(std::strlen(catalog.correctnessReference(name.c_str())), 0u) << name;
        EXPECT_GT(std::strlen(catalog.complexityNote(name.c_str())), 0u) << name;
    }
}

TEST(Registry, SupportMatrixRowsMatchRuntime) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("slideio_processor_algorithm_matrix_" + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id())) +
         ".csv");
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_GT(catalog.writeSupportMatrix(path.u8string().c_str()), 0);

    std::vector<std::string> lines;
    {
        std::ifstream in(path, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            lines.push_back(line);
        }
    }
    std::filesystem::remove(path);
    ASSERT_FALSE(lines.empty());
    const std::vector<std::string> header = splitCsv(lines.front());
    ASSERT_EQ(header.size(), 12u);

    int32_t rowsChecked = 0;
    for (size_t r = 1; r < lines.size(); ++r) {
        const std::vector<std::string> cells = splitCsv(lines[r]);
        ASSERT_EQ(cells.size(), 12u) << lines[r];
        const std::string& name = cells.front();
        if (!isBuiltinName(name.c_str())) {
            continue;
        }
        ++rowsChecked;
        for (int32_t i = 0; i < 11; ++i) {
            const auto type = static_cast<DataType>(i);
            ASSERT_EQ(header[static_cast<size_t>(i) + 1], dataTypeName(type));
            const std::string& cell = cells[static_cast<size_t>(i) + 1];
            ASSERT_TRUE(cell == "yes" || cell == "no") << name << " " << dataTypeName(type);
            // The synthetic scene cannot produce Float16; that type is checked against the declarations.
            const bool runs = type == DataType::Float16
                                  ? catalog.supportedTypes(name.c_str()).contains(type) && Backend::instance().supports(type)
                                  : pipelineValidates(name.c_str(), type);
            EXPECT_EQ(cell == "yes", runs) << name << " " << dataTypeName(type);
        }
    }
    EXPECT_EQ(rowsChecked, static_cast<int32_t>(builtinNames().size()));
}

TEST(Registry, DescribeAllDescribesEveryBuiltin) {
    registerBuiltinOperations();
    const OperationCatalog& catalog = OperationCatalog::instance();
    const int32_t length = catalog.describeAll(nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    ASSERT_EQ(catalog.describeAll(json.data(), length + 1), length);
    json.pop_back();

    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    ASSERT_FALSE(document.HasParseError());
    ASSERT_TRUE(document.IsArray());
    ASSERT_EQ(static_cast<int32_t>(document.Size()), catalog.count() + catalog.ruleCount());
    int32_t builtins = 0;
    bool sawTissueDetect = false;
    for (int32_t i = 0; i < catalog.count(); ++i) {
        const rapidjson::Value& entry = document[static_cast<rapidjson::SizeType>(i)];
        ASSERT_TRUE(entry.IsObject() && entry.HasMember("name") && entry.HasMember("outputPlaneCount"));
        const std::string name = entry["name"].GetString();
        EXPECT_EQ(name, catalog.nameAt(i));
        builtins += isBuiltinName(name.c_str()) ? 1 : 0;

        rapidjson::StringBuffer text;
        rapidjson::Writer<rapidjson::StringBuffer> writer(text);
        entry.Accept(writer);
        ts::expectDescribedParametersSchema(text.GetString());

        // Every built-in takes one plane or three, so each has a figure.
        if (isBuiltinName(name.c_str())) {
            EXPECT_FALSE(entry["outputPlaneCount"].IsNull()) << name;
        }
        if (name == "segment.tissue_detect") {
            // Refuses one plane by default and gives one mask for three.
            sawTissueDetect = true;
            ASSERT_TRUE(entry["outputPlaneCount"].IsInt());
            EXPECT_EQ(entry["outputPlaneCount"].GetInt(), 1);
        }
    }
    EXPECT_GT(builtins, 0);
    EXPECT_TRUE(sawTissueDetect);
    // The object rules follow the operations, and have no tile figures.
    for (int32_t i = 0; i < catalog.ruleCount(); ++i) {
        const rapidjson::Value& entry = document[static_cast<rapidjson::SizeType>(catalog.count() + i)];
        EXPECT_STREQ(entry["name"].GetString(), catalog.ruleNameAt(i));
        EXPECT_FALSE(entry.HasMember("outputPlaneCount")) << catalog.ruleNameAt(i);
    }
}

TEST(Registry, BuiltinFactoryAnswersWithItsDescription) {
    const auto maker = [](const OperationParameters& parameters) {
        return OperationCatalog::instance().create("pixel.gaussian_blur", parameters);
    };
    const auto description = [] {
        return detail::BuiltinDescription{"Blurs.",
                                          {ParameterDescriptor::real("sigma"), ParameterDescriptor::integer("size")}};
    };
    const detail::BuiltinFactory fromDefaults(description(), maker, "reference", "note");
    const detail::BuiltinFactory fromPrototype(description(), maker, maker(OperationParameters()), "reference",
                                               "note");
    for (const detail::BuiltinFactory* factory : {&fromDefaults, &fromPrototype}) {
        EXPECT_STREQ(factory->name(), "pixel.gaussian_blur");
        EXPECT_STREQ(factory->correctnessReference(), "reference");
        EXPECT_STREQ(factory->complexityNote(), "note");
        EXPECT_STREQ(factory->description(), "Blurs.");
        ASSERT_EQ(factory->parameterCount(), 2);
        EXPECT_STREQ(factory->parameterAt(0).name(), "sigma");
        EXPECT_STREQ(factory->parameterAt(1).name(), "size");
        EXPECT_THROW(factory->parameterAt(-1), InvalidArgumentError);
        EXPECT_THROW(factory->parameterAt(2), InvalidArgumentError);
    }
}
