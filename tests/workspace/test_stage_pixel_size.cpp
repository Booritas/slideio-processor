// Requirements: UR-SEG-6, UR-STG-1, UR-STG-8
// A stage run measures with the workspace's pixel-size override when it has one (design §4.1).
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;
using testing_support::writeBlobSlide;

namespace fs = std::filesystem;

namespace {

constexpr double kSlideMicrons = 25400.0 / 72.0;

PipelineSpec blobChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

// A blob slide (72 dpi, or none when dpi is 0) and a workspace path beside it.
struct Fixture {
    explicit Fixture(double dpi) {
        fs::create_directories(dir.path());
        slide = writeBlobSlide(dir.path() / "slide.tif", 300, 300, 1, dpi).u8string();
        workspace = (dir.path() / "ws").u8string();
    }

    WorkspacePtr create(double pixelSize) const {
        return Workspace::create(workspace.c_str(), slide.c_str(), 0, config, pixelSize);
    }
    WorkspacePtr create() const { return Workspace::create(workspace.c_str(), slide.c_str(), 0, config); }
    WorkspacePtr open(double pixelSize) const { return Workspace::open(workspace.c_str(), config, pixelSize); }

    TempDirectory dir;
    std::string slide;
    std::string workspace;
    Configuration config = Configuration::defaults();
};

StageId declareNuclei(Workspace& ws) {
    const LayerId nuclei = ws.layerLifecycle().declareSemantic("nuclei", ws.layers().pixelLayer());
    StageDefinition def("nuclei");
    def.writesLayer(nuclei).pipeline(blobChain());
    return ws.stages().declare(def);
}

void runStage(Workspace& ws, StageId id) {
    StageRunner runner(ws, id);
    runner.run();
}

// Every stored object: (area, area.um2 or -1 when absent).
std::vector<std::pair<double, double>> areas(Workspace& ws) {
    LayerId layer;
    EXPECT_TRUE(ws.layers().find("nuclei", layer));
    std::vector<std::pair<double, double>> out;
    const CursorPtr cursor = ws.store()->objects().query(ObjectQuery().layer(layer));
    while (cursor->next()) {
        Measurement pixels;
        Measurement micrometres;
        EXPECT_TRUE(cursor->current().measurements().find("area", pixels));
        const bool has = cursor->current().measurements().find("area.um2", micrometres);
        out.emplace_back(pixels.value(), has ? micrometres.value() : -1.0);
    }
    return out;
}

void expectScale(const std::vector<std::pair<double, double>>& values, double areaScale) {
    ASSERT_FALSE(values.empty());
    for (const auto& value : values) {
        ASSERT_GE(value.second, 0.0) << "area.um2 is missing";
        EXPECT_DOUBLE_EQ(value.second, value.first * areaScale);
    }
}

} // namespace

TEST(StagePixelSize, OverrideReachesMeasurements) {
    const Fixture f(72.0);
    WorkspacePtr ws = f.create(0.25);
    runStage(*ws, declareNuclei(*ws));
    expectScale(areas(*ws), 0.0625);
}

TEST(StagePixelSize, OverrideCalibratesUncalibratedSlide) {
    const Fixture f(0.0);
    WorkspacePtr ws = f.create(0.25);
    runStage(*ws, declareNuclei(*ws));
    expectScale(areas(*ws), 0.0625);
}

TEST(StagePixelSize, NoOverrideAsToday) {
    const Fixture f(72.0);
    WorkspacePtr ws = f.create();
    runStage(*ws, declareNuclei(*ws));
    expectScale(areas(*ws), kSlideMicrons * kSlideMicrons);
}

TEST(StagePixelSize, RerunAfterChangeRewritesValues) {
    const Fixture f(72.0);
    {
        WorkspacePtr ws = f.create(0.25);
        runStage(*ws, declareNuclei(*ws));
        expectScale(areas(*ws), 0.0625);
        ws->close();
    }
    WorkspacePtr ws = f.open(0.5);
    LayerId layer;
    ASSERT_TRUE(ws->layers().find("nuclei", layer));
    const StageId id = ws->stages().at(0);
    EXPECT_TRUE(ws->stages().isStale(id));
    runStage(*ws, id);
    expectScale(areas(*ws), 0.25);
}
