// Requirements: UR-API-2, UR-RES-7, UR-RES-8, UR-RES-9, UR-RES-11, UR-SEG-6, UR-SPA-3
#include "run/csv_columns.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/run/run.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <gtest/gtest.h>
#include <tiffio.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <limits>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace slideio::processor;
namespace fs = std::filesystem;
namespace ts = slideio::processor::testing_support;

namespace {

std::string pipelineJson(const PipelineSpec& spec) {
    const int32_t length = spec.toJson(nullptr, 0);
    std::string text(static_cast<size_t>(length) + 1, '\0');
    spec.toJson(&text[0], length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

std::string record(const std::string& name, const std::string& writes, const std::string& restriction,
                   const std::string& raster, const PipelineSpec& pipeline) {
    return "{\"stageRecordVersion\":1,\"stage\":\"" + name + "\",\"readsLayers\":[],\"writesLayers\":[" + writes +
           "],\"annotatesLayers\":[],\"restrictToLayer\":" + restriction +
           ",\"readsLayersAsRaster\":[],\"writesRaster\":" + raster +
           ",\"readsRasters\":[],\"dependsOn\":[],\"pipeline\":" + pipelineJson(pipeline) + "}";
}

PipelineSpec blobChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

PipelineSpec probChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.gaussian_blur", OperationParameters());
    return spec;
}

// The three-stage file of the slide-run tests: tissue, nuclei restricted to it, and prob.
PipelineFile threeStageFile() {
    const std::string stages = record("tissue", "\"tissue\"", "null", "null", blobChain()) + "," +
                               record("nuclei", "\"nuclei\"", "\"tissue\"", "null", blobChain()) + "," +
                               record("prob", "", "null", "\"prob\"", probChain());
    const std::string json =
        std::string("{\"formatVersion\":1,\"requires\":[],"
                    "\"layers\":[{\"name\":\"tissue\"},{\"name\":\"nuclei\",\"parent\":\"tissue\"}],"
                    "\"rasters\":[{\"name\":\"prob\",\"type\":\"Float32\",\"planes\":1}],"
                    "\"stages\":[") +
        stages +
        "],\"exports\":["
        "{\"kind\":\"csv\",\"file\":\"nuclei.csv\",\"layer\":\"nuclei\"},"
        "{\"kind\":\"geojson\",\"file\":\"nuclei.geojson\",\"layer\":\"nuclei\"},"
        "{\"kind\":\"labelMask\",\"file\":\"nuclei-mask.ome.tif\",\"layer\":\"nuclei\"},"
        "{\"kind\":\"rasterTiff\",\"file\":\"prob.ome.tif\",\"raster\":\"prob\"}]}";
    return PipelineFile::fromJson(json.c_str());
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The text without its "#" lines: the provenance comments, which carry the store's creation time.
std::string withoutComments(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    std::string kept;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] == '#') continue;
        kept += line + "\n";
    }
    return kept;
}

// A blob slide run through the three-stage file by SlideRun, so a workspace and the run's own
// exports exist; each test opens the workspace afresh.
struct Fixture {
    Fixture() {
        fs::create_directories(dir.path());
        const std::string slide = ts::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
        workspace = (dir.path() / "ws").u8string();
        out = (dir.path() / "out").u8string();
        file = threeStageFile();
        SlideRun(file, slide.c_str(), 0, workspace.c_str(), out.c_str(), Configuration::defaults()).run();
        fs::create_directories(dir.path() / "again");
    }
    WorkspacePtr openReadOnly() const { return Workspace::openReadOnly(workspace.c_str(), Configuration::defaults()); }
    std::string again(const char* name) const { return (dir.path() / "again" / name).u8string(); }

    ts::TempDirectory dir;
    std::string workspace;
    std::string out;
    PipelineFile file;
};

void expectRefused(const std::function<void()>& call, const std::string& name) {
    try {
        call();
        FAIL() << "expected InvalidArgumentError naming " << name;
    } catch (const InvalidArgumentError& e) {
        const std::string what = e.what();
        EXPECT_EQ(what.rfind("writeExport: ", 0), 0u) << what;
        EXPECT_NE(what.find(name), std::string::npos) << what;
    }
}

} // namespace

TEST(WorkspaceExport, CsvMatchesSlideRun) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const std::string path = f.again("nuclei.csv");
    const ExportResult result =
        writeExport(*ws, f.file.exportAt(0), path.c_str(), nullptr, nullptr, CancellationToken());
    EXPECT_FALSE(result.wasCancelled());
    const std::string written = withoutComments(readFile(fs::u8path(path)));
    ASSERT_FALSE(written.empty());
    EXPECT_EQ(written, withoutComments(readFile(fs::u8path(f.out) / "nuclei.csv")));
}

TEST(WorkspaceExport, EachKindWrites) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const char* names[] = {"nuclei.csv", "nuclei.geojson", "nuclei-mask.ome.tif", "prob.ome.tif"};
    for (int32_t i = 1; i < 4; ++i) {
        const std::string path = f.again(names[i]);
        const ExportResult result =
            writeExport(*ws, f.file.exportAt(i), path.c_str(), "slide-1", nullptr, CancellationToken());
        EXPECT_GT(result.bytesWritten(), 0) << names[i];
        EXPECT_TRUE(fs::exists(fs::u8path(path))) << names[i];
        EXPECT_FALSE(fs::exists(fs::u8path(path + ".partial"))) << names[i];
    }
}

TEST(WorkspaceExport, ReadOnlyWorkspace) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    ASSERT_TRUE(ws->isReadOnly());
    const std::string path = f.again("nuclei.csv");
    const ExportResult result = writeExport(*ws, f.file.exportAt(0), path.c_str(), "", nullptr, CancellationToken());
    EXPECT_GT(result.bytesWritten(), 0);
}

TEST(WorkspaceExport, UnknownLayerRefused) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const std::string path = f.again("x.csv");
    expectRefused(
        [&] {
            writeExport(*ws, ExportSpec::csv("x.csv", "ghost-layer"), path.c_str(), nullptr, nullptr,
                        CancellationToken());
        },
        "ghost-layer");
    EXPECT_FALSE(fs::exists(fs::u8path(path)));
}

TEST(WorkspaceExport, UnknownRasterRefused) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const std::string path = f.again("x.ome.tif");
    expectRefused(
        [&] {
            writeExport(*ws, ExportSpec::rasterTiff("x.ome.tif", "ghost-raster"), path.c_str(), nullptr, nullptr,
                        CancellationToken());
        },
        "ghost-raster");
}

TEST(WorkspaceExport, UnwrittenRasterRefused) {
    Fixture f;
    {
        WorkspacePtr writable = Workspace::open(f.workspace.c_str(), Configuration::defaults());
        writable->store()->rasters().declare(RasterDeclaration("idle", DataType::Float32, 1));
        writable->close();
    }
    const WorkspacePtr ws = f.openReadOnly();
    const std::string path = f.again("idle.ome.tif");
    expectRefused(
        [&] {
            writeExport(*ws, ExportSpec::rasterTiff("idle.ome.tif", "idle"), path.c_str(), nullptr, nullptr,
                        CancellationToken());
        },
        "idle");
}

TEST(WorkspaceExport, EmptyPathRefused) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    EXPECT_THROW(writeExport(*ws, f.file.exportAt(0), nullptr, nullptr, nullptr, CancellationToken()),
                 InvalidArgumentError);
    EXPECT_THROW(writeExport(*ws, f.file.exportAt(0), "", nullptr, nullptr, CancellationToken()),
                 InvalidArgumentError);
}

TEST(WorkspaceExport, CancelledLeavesNoFile) {
    Fixture f;
    const WorkspacePtr ws = f.openReadOnly();
    CancellationSource source;
    source.cancel();
    const std::string path = f.again("nuclei.csv");
    const ExportResult result = writeExport(*ws, f.file.exportAt(0), path.c_str(), nullptr, nullptr, source.token());
    EXPECT_TRUE(result.wasCancelled());
    EXPECT_FALSE(fs::exists(fs::u8path(path)));
    EXPECT_FALSE(fs::exists(fs::u8path(path + ".partial")));
}

namespace {

// The three-stage file run over a slide with no resolution of its own, with the override 0.25 um.
struct OverrideFixture {
    OverrideFixture() {
        fs::create_directories(dir.path() / "again");
        slide = ts::writeBlobSlide(dir.path() / "slide.tif", 600, 600).u8string();
        workspace = (dir.path() / "ws").u8string();
        file = threeStageFile();
        SlideRun run(file, slide.c_str(), 0, workspace.c_str(), (dir.path() / "out").u8string().c_str(),
                     Configuration::defaults());
        run.pixelSizeMicrons(0.25);
        run.run();
    }
    WorkspacePtr openReadOnly() const { return Workspace::openReadOnly(workspace.c_str(), Configuration::defaults()); }
    fs::path again(const char* name) const { return dir.path() / "again" / name; }

    ts::TempDirectory dir;
    std::string slide;
    std::string workspace;
    PipelineFile file;
};

std::shared_ptr<slideio::Scene> reopen(const fs::path& file) {
    std::shared_ptr<slideio::Slide> slide = slideio::openSlide(file.u8string(), "OMETIFF");
    if (!slide || slide->getNumScenes() != 1) return nullptr;
    return slide->getScene(0);
}

// The resolution of a written TIFF, in micrometres.
double micrometresOf(const fs::path& file) {
    const std::shared_ptr<slideio::Scene> scene = reopen(file);
    EXPECT_NE(scene, nullptr);
    if (!scene) return 0.0;
    return std::get<0>(scene->getResolution()) * 1e6;
}

} // namespace

TEST(WorkspaceExportPixelSize, CsvAndGeoJsonCarryOverride) {
    OverrideFixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const std::string csv = f.again("nuclei.csv").u8string();
    writeExport(*ws, f.file.exportAt(0), csv.c_str(), "", nullptr, CancellationToken());
    ts::expectCsvAreasScaled(fs::u8path(csv), *ws, "nuclei", 0.0625);
    const std::string geoJson = f.again("nuclei.geojson").u8string();
    writeExport(*ws, f.file.exportAt(1), geoJson.c_str(), "", nullptr, CancellationToken());
    const std::string text = readFile(fs::u8path(geoJson));
    EXPECT_NE(text.find("area.um2"), std::string::npos);
}

TEST(WorkspaceExportPixelSize, LabelMaskTagUsesOverride) {
    OverrideFixture f;
    const WorkspacePtr ws = f.openReadOnly();
    const fs::path path = f.again("nuclei-mask.ome.tif");
    writeExport(*ws, f.file.exportAt(2), path.u8string().c_str(), nullptr, nullptr, CancellationToken());
    EXPECT_NEAR(micrometresOf(path), 0.25, 1e-6);
}

// A read-only workspace answers pixelSizeMicrons() as of its open, but its exports read the stored
// value: another process changed the override after the reader opened.
TEST(WorkspaceExportPixelSize, ReadOnlyExportReadsTheStoredValueAtExportTime) {
    OverrideFixture f;
    const WorkspacePtr reader = f.openReadOnly();
    ASSERT_EQ(reader->pixelSizeMicrons(), 0.25);
    {
        const WorkspacePtr writer = Workspace::open(f.workspace.c_str(), Configuration::defaults(), 0.5);
        EXPECT_EQ(writer->pixelSizeMicrons(), 0.5);
    }
    EXPECT_EQ(reader->pixelSizeMicrons(), 0.25);
    const fs::path path = f.again("nuclei-mask.ome.tif");
    writeExport(*reader, f.file.exportAt(2), path.u8string().c_str(), nullptr, nullptr, CancellationToken());
    EXPECT_NEAR(micrometresOf(path), 0.5, 1e-6);
}

TEST(WorkspaceExportPixelSize, RasterTagUsesOverrideTimesScale) {
    ts::TempDirectory dir;
    fs::create_directories(dir.path() / "again");
    // A two-level slide and a stage that analyses at level 1, whose raster is written at scale 2.
    const std::string slide = ts::writeBlobSlide(dir.path() / "slide.svs", 600, 600, 2).u8string();
    PipelineSpec prob = probChain();
    prob.analysisLevel(1);
    const std::string json =
        std::string("{\"formatVersion\":1,\"requires\":[],\"layers\":[],"
                    "\"rasters\":[{\"name\":\"prob\",\"type\":\"Float32\",\"planes\":1}],\"stages\":[") +
        record("prob", "", "null", "\"prob\"", prob) +
        "],\"exports\":[{\"kind\":\"rasterTiff\",\"file\":\"prob.ome.tif\",\"raster\":\"prob\"}]}";
    const PipelineFile file = PipelineFile::fromJson(json.c_str());
    const std::string workspace = (dir.path() / "ws").u8string();
    const std::string out = (dir.path() / "out").u8string();
    SlideRun run(file, slide.c_str(), 0, workspace.c_str(), out.c_str(), Configuration::defaults());
    run.pixelSizeMicrons(0.25);
    run.run();

    const WorkspacePtr ws = Workspace::openReadOnly(workspace.c_str(), Configuration::defaults());
    RasterId raster;
    ASSERT_TRUE(ws->store()->rasters().find("prob", raster));
    ASSERT_EQ(ws->store()->rasters().writtenAtLevel(raster), 1);
    const fs::path path = dir.path() / "again" / "prob.ome.tif";
    writeExport(*ws, file.exportAt(0), path.u8string().c_str(), nullptr, nullptr, CancellationToken());
    EXPECT_NEAR(micrometresOf(path), 0.5, 1e-6);
}

namespace {

// Rewrites the Y resolution tag of a one-directory TIFF, so the slide's pixels are not square.
void makeAnisotropic(const fs::path& file, double yDotsPerInch) {
    TIFF* t = TIFFOpen(file.u8string().c_str(), "r+");
    ASSERT_NE(t, nullptr);
    TIFFSetField(t, TIFFTAG_YRESOLUTION, yDotsPerInch);
    ASSERT_NE(TIFFRewriteDirectory(t), 0);
    TIFFClose(t);
}

} // namespace

// No override: the TIFF exports keep tagging with the scene's x resolution, even when the scene
// is anisotropic and so has no single pixel size (Workspace::pixelSizeMicrons() is 0).
TEST(WorkspaceExportPixelSize, NoOverrideKeepsXResolutionOfAnisotropicSlide) {
    ts::TempDirectory dir;
    fs::create_directories(dir.path() / "again");
    const fs::path slidePath = ts::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1, 72.0);
    makeAnisotropic(slidePath, 144.0);
    const std::string slide = slidePath.u8string();
    const std::string workspace = (dir.path() / "ws").u8string();
    const PipelineFile file = threeStageFile();
    SlideRun(file, slide.c_str(), 0, workspace.c_str(), (dir.path() / "out").u8string().c_str(),
             Configuration::defaults())
        .run();

    const WorkspacePtr ws = Workspace::openReadOnly(workspace.c_str(), Configuration::defaults());
    ASSERT_FALSE(ws->pixelSizeOverridden());
    ASSERT_EQ(ws->pixelSizeMicrons(), 0.0);
    const double xMicrons = 25400.0 / 72.0;
    const char* names[] = {"nuclei-mask.ome.tif", "prob.ome.tif"};
    for (int32_t i = 0; i < 2; ++i) {
        const fs::path path = dir.path() / "again" / names[i];
        writeExport(*ws, file.exportAt(i + 2), path.u8string().c_str(), nullptr, nullptr, CancellationToken());
        EXPECT_NEAR(micrometresOf(path), xMicrons, 1e-3) << names[i];
    }
}

namespace {

// Page 0 of a one-plane Float64 TIFF that fits one tile, read through libtiff, row by row.
struct Page {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<double> samples;
};

Page firstPage(const fs::path& file) {
    Page page;
    TIFF* t = TIFFOpen(file.u8string().c_str(), "r");
    EXPECT_NE(t, nullptr);
    if (t == nullptr) return page;
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    uint16_t bits = 0;
    TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &page.width);
    TIFFGetField(t, TIFFTAG_IMAGELENGTH, &page.height);
    TIFFGetField(t, TIFFTAG_TILEWIDTH, &tileWidth);
    TIFFGetField(t, TIFFTAG_TILELENGTH, &tileHeight);
    TIFFGetField(t, TIFFTAG_BITSPERSAMPLE, &bits);
    EXPECT_EQ(bits, 64);
    EXPECT_LE(page.width, tileWidth);
    EXPECT_LE(page.height, tileHeight);
    if (bits == 64 && page.width <= tileWidth && page.height <= tileHeight) {
        std::vector<double> tile(static_cast<size_t>(TIFFTileSize(t)) / sizeof(double));
        EXPECT_GT(TIFFReadTile(t, tile.data(), 0, 0, 0, 0), 0);
        for (uint32_t y = 0; y < page.height; ++y) {
            const auto row = tile.begin() + static_cast<std::ptrdiff_t>(y) * tileWidth;
            page.samples.insert(page.samples.end(), row, row + page.width);
        }
    }
    TIFFClose(t);
    return page;
}

} // namespace

// A density grid is written at level 0 with one pixel per cell: its export has the grid's size
// and the cell's pixel size, not the slide's.
TEST(WorkspaceExport, DensityRasterHasOneSamplePerCell) {
    ts::TempDirectory dir;
    fs::create_directories(dir.path());
    const std::string slide = ts::writeBlobSlide(dir.path() / "slide.tif", 650, 650).u8string();
    const WorkspacePtr ws = Workspace::create((dir.path() / "ws").u8string().c_str(), slide.c_str(), 0,
                                              Configuration::defaults(), 0.25);
    const LayerId cells = ws->layerLifecycle().declareSemantic("cells", ws->layers().pixelLayer());

    // 10 x 10 squares at (5, 5), (15, 15) and (640, 640).
    const fs::path squares = dir.path() / "cells.geojson";
    {
        std::ofstream out(squares, std::ios::binary);
        out << R"({"type":"FeatureCollection","features":[)";
        const char* separator = "";
        for (const int at : {5, 15, 640}) {
            const int to = at + 10;
            out << separator << R"({"type":"Feature","properties":{},"geometry":{"type":"Polygon","coordinates":[[)"
                << "[" << at << "," << at << "],[" << to << "," << at << "],[" << to << "," << to << "],[" << at << ","
                << to << "],[" << at << "," << at << "]]]}}";
            separator = ",";
        }
        out << "]}";
    }
    StageDefinition import("import-cells");
    import.writesLayer(cells).importsFile(ImportKind::GeoJson, squares.u8string().c_str());
    StageRunner(*ws, ws->stages().declare(import)).run();

    const RasterId raster = ws->store()->rasters().declare(RasterDeclaration("density", DataType::Float64, 1));
    StageDefinition density("density");
    density.selectsObjects(ObjectQuery().layer(cells))
        .objectRule("object.density", OperationParameters().setInt("cellSizePx", 100))
        .writesRaster(raster);
    StageRunner(*ws, ws->stages().declare(density)).run();
    ASSERT_EQ(ws->store()->rasters().writtenAtLevel(raster), 0);
    EXPECT_EQ(ws->store()->rasters().writtenScale(raster), 100.0);

    const fs::path path = dir.path() / "density.ome.tif";
    writeExport(*ws, ExportSpec::rasterTiff("density.ome.tif", "density"), path.u8string().c_str(), nullptr, nullptr,
                CancellationToken());
    ws->close();

    const Page page = firstPage(path);
    EXPECT_EQ(page.width, 7u);
    EXPECT_EQ(page.height, 7u);
    std::vector<double> expected(49, 0.0);
    expected[0] = 2.0;
    expected[48] = 1.0;  // the last cell, which reaches past the scene
    EXPECT_EQ(page.samples, expected);
    EXPECT_NEAR(micrometresOf(path), 25.0, 1e-6);
}
