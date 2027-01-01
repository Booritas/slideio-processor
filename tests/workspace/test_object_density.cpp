// Requirements: UR-SPA-3, UR-STG-14
// The built-in rule object.density run by StageRunner: the selected objects are binned by their
// anchor pixel into a coarse grid, and the grid is written as a Float64 raster.
#include "common/temp_path.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kDensity = "object.density";

using Outline = std::vector<Point64>;

// A 10 x 10 square named by its top-left corner.
Outline squareAt(Point64 at) {
    return {{at.x, at.y}, {at.x + 10, at.y}, {at.x + 10, at.y + 10}, {at.x, at.y + 10}};
}

// The hand scene on a 650 x 650 slide, by top-left corner.
const std::vector<Point64> kCorners = {{5, 5}, {15, 15}, {100, 100}, {199, 199}, {250, 120}, {640, 640}};

std::string collection(const std::vector<Point64>& corners) {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (size_t i = 0; i < corners.size(); ++i) {
        if (i > 0) out += ",";
        out += R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[)";
        const Outline outline = squareAt(corners[i]);
        for (const Point64& p : outline) out += "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "],";
        out += "[" + std::to_string(outline.front().x) + "," + std::to_string(outline.front().y) +
               R"(]]]},"properties":{}})";
    }
    return out + "]}";
}

OperationParameters cellPx(int64_t size) { return OperationParameters().setInt("cellSizePx", size); }
OperationParameters cellUm(double size) { return OperationParameters().setDouble("cellSizeUm", size); }

// The cells of a columns x rows grid that are not 0.
std::map<std::pair<int64_t, int64_t>, double> filled(const std::vector<double>& grid, int64_t columns) {
    std::map<std::pair<int64_t, int64_t>, double> out;
    for (size_t k = 0; k < grid.size(); ++k) {
        const int64_t at = static_cast<int64_t>(k);
        if (grid[k] != 0.0) out[{at % columns, at / columns}] = grid[k];
    }
    return out;
}

using Cells = std::map<std::pair<int64_t, int64_t>, double>;

}  // namespace

class ObjectDensity : public ::testing::Test {
protected:
    void TearDown() override {
        if (workspace) workspace->close();
    }

    // Creates the workspace on a blob slide of side x side, imports the squares as the layer
    // `cells` and declares the raster `density`. `pixelSize` above 0 is in micrometres.
    void open(const std::vector<Point64>& corners = kCorners, double pixelSize = 0.0, int32_t side = 650,
              const Configuration& configuration = Configuration::defaults()) {
        fs::create_directories(dir.path());
        const std::string slide =
            testing_support::writeBlobSlide(dir.path() / "slide.tif", side, side, 1, 0).u8string();
        const std::string path = (dir.path() / "ws").u8string();
        workspace = pixelSize > 0.0 ? Workspace::create(path.c_str(), slide.c_str(), 0, configuration, pixelSize)
                                    : Workspace::create(path.c_str(), slide.c_str(), 0, configuration);
        cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
        const std::string file = (dir.path() / "cells.geojson").u8string();
        writeFile(fs::u8path(file), collection(corners));
        StageDefinition def("import-cells");
        def.writesLayer(cells).importsFile(ImportKind::GeoJson, file.c_str());
        StageRunner(*workspace, workspace->stages().declare(def)).run();
        raster = workspace->store()->rasters().declare(RasterDeclaration("density", DataType::Float64, 1));
    }

    StageDefinition definition(const OperationParameters& parameters) const {
        StageDefinition def("density");
        def.selectsObjects(ObjectQuery().layer(cells)).objectRule(kDensity, parameters).writesRaster(raster);
        return def;
    }

    void run(const OperationParameters& parameters) {
        const StageId id = workspace->stages().declare(definition(parameters));
        StageRunner runner(*workspace, id);
        runner.run();
        annotated = runner.objectsAnnotated();
        skipped = runner.objectsSkipped();
        EXPECT_EQ(workspace->stages().status(id), StageStatus::Complete);
    }

    void expectRefused(const OperationParameters& parameters, const std::string& text) {
        SCOPED_TRACE(text);
        const StageId id = workspace->stages().declare(definition(parameters));
        try {
            StageRunner(*workspace, id).run();
            ADD_FAILURE() << "no StageError";
        } catch (const StageError& e) {
            EXPECT_STREQ(e.stageName(), "density");
            EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
        }
        EXPECT_EQ(workspace->stages().status(id), StageStatus::Pending);
    }

    // The columns x rows samples of the raster, whose pixel is c level-0 pixels.
    std::vector<double> grid(int64_t columns, int64_t rows, int64_t c) const {
        std::vector<double> samples(static_cast<size_t>(columns * rows), -1.0);
        const BlockPlane plane{samples.data(), DataType::Float64,
                               columns * static_cast<int64_t>(sizeof(double)), 0};
        BlockView view(columns, rows, Rect64{0, 0, columns * c, rows * c}, 0, &plane, 1);
        workspace->store()->rasters().sourceFor(raster)->fillTile(view);
        return samples;
    }

    // The anchors of the imported cells, as the store reads them back.
    std::set<std::pair<int64_t, int64_t>> anchors() const {
        std::set<std::pair<int64_t, int64_t>> out;
        const StorePtr store = workspace->store();
        const CursorPtr cursor = store->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) {
            const Point64 at = cursor->current().id().anchorPoint();
            out.insert({at.x, at.y});
        }
        return out;
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId cells;
    RasterId raster;
    int64_t annotated = -1;
    int64_t skipped = -1;
};

TEST_F(ObjectDensity, CountsByHand) {
    open();
    // The expected cells below take each square's anchor to be its top-left corner.
    std::set<std::pair<int64_t, int64_t>> corners;
    for (const Point64& at : kCorners) corners.insert({at.x, at.y});
    ASSERT_EQ(anchors(), corners);

    run(cellPx(100));

    const Cells expected = {{{0, 0}, 2.0}, {{1, 1}, 2.0}, {{2, 1}, 1.0}, {{6, 6}, 1.0}};
    EXPECT_EQ(filled(grid(7, 7, 100), 7), expected);
    EXPECT_EQ(annotated, 6);
    EXPECT_EQ(skipped, 0);
}

TEST_F(ObjectDensity, TheLastPartialCellCounts) {
    open({{640, 640}});
    run(cellPx(100));
    // Column and row 6 cover 600..699; the scene ends at 649.
    EXPECT_EQ(filled(grid(7, 7, 100), 7), (Cells{{{6, 6}, 1.0}}));
    EXPECT_EQ(workspace->store()->rasters().writtenAtLevel(raster), 0);
}

TEST_F(ObjectDensity, AnAnchorAtACellsFirstAndLastPixelIsInThatCell) {
    open({{100, 100}, {199, 199}});
    run(cellPx(100));
    EXPECT_EQ(filled(grid(7, 7, 100), 7), (Cells{{{1, 1}, 2.0}}));
}

TEST_F(ObjectDensity, CellSizeInMicrometres) {
    open(kCorners, 0.25);
    run(cellUm(2.5));  // 10 pixels
    const Cells expected = {{{0, 0}, 1.0},   {{1, 1}, 1.0},   {{10, 10}, 1.0},
                            {{19, 19}, 1.0}, {{25, 12}, 1.0}, {{64, 64}, 1.0}};
    EXPECT_EQ(filled(grid(65, 65, 10), 65), expected);
}

TEST_F(ObjectDensity, ATinyCellSizeIsOnePixel) {
    open(kCorners, 1.0);
    run(cellUm(0.1));
    const std::vector<double> samples = grid(650, 650, 1);
    EXPECT_EQ(samples[5 * 650 + 5], 1.0);
    EXPECT_EQ(samples[5 * 650 + 6], 0.0);
    EXPECT_EQ(filled(samples, 650).size(), kCorners.size());
}

TEST_F(ObjectDensity, AGridWiderThanOneTileIsWrittenWhole) {
    // 1100 columns and rows: two tiles of at most 1024 cells each way.
    open({{5, 5}, {1050, 7}, {7, 1050}, {1080, 1080}}, 0.0, 1100);
    run(cellPx(1));
    EXPECT_EQ(filled(grid(1100, 1100, 1), 1100),
              (Cells{{{5, 5}, 1.0}, {{1050, 7}, 1.0}, {{7, 1050}, 1.0}, {{1080, 1080}, 1.0}}));
}

TEST_F(ObjectDensity, DensityPerSquareMillimetre) {
    open(kCorners, 1.0);
    run(cellPx(100).setString("statistic", "Density"));
    // A cell is 0.1 mm wide, 0.01 mm^2.
    const std::vector<double> samples = grid(7, 7, 100);
    EXPECT_DOUBLE_EQ(samples[0], 200.0);
    EXPECT_DOUBLE_EQ(samples[1 * 7 + 2], 100.0);
    EXPECT_EQ(samples[1 * 7 + 0], 0.0);
}

TEST_F(ObjectDensity, DensityWithoutAPixelSizeIsRefused) {
    open();
    expectRefused(cellPx(100).setString("statistic", "Density"),
                  "object.density: parameter 'statistic' Density needs the workspace's pixel size");
}

TEST_F(ObjectDensity, CellSizeUmWithoutAPixelSizeIsRefused) {
    open();
    expectRefused(cellUm(25.0), "object.density: parameter 'cellSizeUm' needs the workspace's pixel size");
}

TEST_F(ObjectDensity, AnAssertingStageMustExistAndBeDeclared) {
    open();
    const auto asserted = [](const char* stage) {
        return cellPx(100).setString("statistic", "Sum").setString("measurement", "score").setString("assertedBy",
                                                                                                    stage);
    };
    expectRefused(asserted("nowhere"),
                  "object.density: parameter 'assertedBy' names stage \"nowhere\", which the workspace does not have");
    expectRefused(asserted("import-cells"),
                  "object.density: parameter 'assertedBy' names stage \"import-cells\", which the stage does not "
                  "declare with dependsOn");
}

TEST_F(ObjectDensity, AnAnchorOutsideTheSceneIsSkipped) {
    open({{5, 5}, {700, 700}});
    run(cellPx(100));
    EXPECT_EQ(filled(grid(7, 7, 100), 7), (Cells{{{0, 0}, 1.0}}));
    EXPECT_EQ(annotated, 1);
    EXPECT_EQ(skipped, 1);
}

TEST_F(ObjectDensity, EveryParameterRefusal) {
    const auto refused = [](const OperationParameters& parameters, const std::string& text) {
        try {
            OperationCatalog::instance().createRule(kDensity, parameters);
            ADD_FAILURE() << "accepted, expected: " << text;
        } catch (const InvalidArgumentError& e) {
            EXPECT_EQ(std::string(e.what()), "object.density: parameter " + text);
        }
    };
    refused(cellPx(10).setDouble("cellSizeUm", 10.0), "'cellSizePx' and cellSizeUm are both given; give one");
    refused(OperationParameters(), "'cellSizePx' or cellSizeUm is needed");
    refused(cellUm(0.0), "'cellSizeUm' must be finite and above 0");
    refused(cellUm(-1.0), "'cellSizeUm' must be finite and above 0");
    // OperationParameters itself refuses a value that is not finite.
    refused(cellPx(0), "'cellSizePx' must be at least 1");
    refused(cellPx(10).setString("statistic", "Sum"), "'measurement' is needed by statistic Sum");
    refused(cellPx(10).setString("statistic", "Mean"), "'measurement' is needed by statistic Mean");
    refused(cellPx(10).setString("measurement", "score"), "'measurement' has no use with statistic Count");
    refused(cellPx(10).setString("statistic", "Density").setString("measurement", "score"),
            "'measurement' has no use with statistic Density");
    refused(cellPx(10).setString("assertedBy", "classify"), "'assertedBy' has no use with statistic Count");
    refused(cellPx(10).setString("statistic", "Sum").setString("assertedBy", "classify"),
            "'assertedBy' needs the measurement it asserted, in measurement");
}

TEST_F(ObjectDensity, AGridAboveTheMemoryCeilingIsRefused) {
    open(kCorners, 0.0, 650, ConfigurationBuilder(Configuration::defaults()).memoryCeilingBytes(1000).build());
    expectRefused(cellPx(1),
                  "object.density: parameter 'cellSizePx' 1 gives a grid of 650 x 650 cells, 3380000 bytes, above "
                  "the memory ceiling of 1000 bytes");
}

TEST_F(ObjectDensity, SumAndMeanNeedTwiceTheMemory) {
    // 7 x 7 cells: 392 bytes for Count, 784 with the counts of Sum and Mean.
    open(kCorners, 0.0, 650, ConfigurationBuilder(Configuration::defaults()).memoryCeilingBytes(500).build());
    expectRefused(cellPx(100).setString("statistic", "Mean").setString("measurement", "score"),
                  "gives a grid of 7 x 7 cells, 784 bytes, above the memory ceiling of 500 bytes");
    run(cellPx(100));
}

TEST_F(ObjectDensity, TheDescriptorNamesTheRaster) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    std::string text(static_cast<size_t>(catalog.describe(kDensity, nullptr, 0)) + 1, '\0');
    catalog.describe(kDensity, &text[0], static_cast<int32_t>(text.size()));

    rapidjson::Document json;
    json.Parse(text.c_str());
    ASSERT_FALSE(json.HasParseError()) << text;
    ASSERT_TRUE(json["writesRaster"].IsObject()) << text;
    EXPECT_STREQ(json["writesRaster"]["type"].GetString(), "Float64");
    EXPECT_EQ(json["writesRaster"]["planes"].GetInt(), 1);
    EXPECT_NE(std::strlen(json["description"].GetString()), 0u);
    EXPECT_STREQ(json["correctnessReference"].GetString(), "Analytic: hand-laid objects on a grid");

    const auto& properties = json["parameters"]["properties"];
    std::vector<std::string> keys;
    for (auto p = properties.MemberBegin(); p != properties.MemberEnd(); ++p) keys.push_back(p->name.GetString());
    EXPECT_EQ(keys, (std::vector<std::string>{"cellSizeUm", "cellSizePx", "statistic", "measurement", "assertedBy"}));
    std::vector<std::string> statistics;
    for (const auto& value : properties["statistic"]["enum"].GetArray()) statistics.push_back(value.GetString());
    EXPECT_EQ(statistics, (std::vector<std::string>{"Count", "Density", "Sum", "Mean"}));
    EXPECT_STREQ(properties["statistic"]["default"].GetString(), "Count");
}

TEST_F(ObjectDensity, ARerunReplacesTheGrid) {
    open();
    run(cellPx(100));
    run(cellPx(325));
    EXPECT_EQ(grid(2, 2, 325), (std::vector<double>{5.0, 0.0, 0.0, 1.0}));
}
