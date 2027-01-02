// Requirements: UR-SEG-14, UR-SEG-19, UR-SEG-20, UR-SEG-21, UR-RES-21
// measure.intensity and measure.texture through the workspace: a stage measures the objects an import stage
// wrote over a stain-separated chain and asserts the figures on them. measure.spots, on the nuclei another stage
// segmented. And pixel.texture, whose planes a stage stores as a raster.
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/algorithm/measure/measure_intensity.hpp>
#include <slideio/processor/algorithm/measure/measure_spots.hpp>
#include <slideio/processor/algorithm/measure/measure_texture.hpp>
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/algorithm/pixel/texture.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr int32_t kWidth = 256;
constexpr int32_t kHeight = 192;

// The mask's regions, over several tiles of 64.
const std::vector<Rect64>& regions() {
    static const std::vector<Rect64> all{{10, 10, 20, 15}, {50, 40, 100, 30}, {200, 150, 56, 42}};
    return all;
}

// The Float32 planes of a run at level 0, as doubles.
class PlaneSink : public RasterSink {
public:
    void writeTile(const BlockView& tile) override {
        std::lock_guard<std::mutex> lock(mutex_);
        ++tiles_;
        planes.resize(static_cast<size_t>(tile.planeCount()), std::vector<double>(size_t{kWidth} * kHeight));
        const Rect64 rect = tile.slideRect();
        for (int32_t p = 0; p < tile.planeCount(); ++p) {
            ASSERT_EQ(tile.planeType(p), DataType::Float32);
            for (int64_t y = 0; y < tile.height(); ++y) {
                const auto* row = static_cast<const uint8_t*>(tile.planeData(p)) + y * tile.planeRowStrideBytes(p);
                for (int64_t x = 0; x < tile.width(); ++x) {
                    float v = 0.0f;
                    std::memcpy(&v, row + x * 4, 4);
                    planes[static_cast<size_t>(p)][static_cast<size_t>((rect.y + y) * kWidth + rect.x + x)] = v;
                }
            }
        }
    }
    void flush() override {}
    int64_t tilesWritten() const override { return tiles_; }

    std::vector<std::vector<double>> planes;

private:
    std::mutex mutex_;
    int64_t tiles_ = 0;
};

// The mean over the 3x3 windows wholly inside @p box of the standard deviation of their
// samples in @p plane, each window summed afresh around its own mean.
double meanWindowDeviation(const std::vector<double>& plane, const Rect64& box) {
    double sumOfDeviations = 0.0;
    int64_t windows = 0;
    for (int64_t y = box.y + 1; y < box.bottom() - 1; ++y) {
        for (int64_t x = box.x + 1; x < box.right() - 1; ++x) {
            std::vector<double> samples;
            for (int64_t wy = y - 1; wy <= y + 1; ++wy) {
                for (int64_t wx = x - 1; wx <= x + 1; ++wx) {
                    samples.push_back(plane[static_cast<size_t>(wy * kWidth + wx)]);
                }
            }
            double mean = 0.0;
            for (const double v : samples) mean += v / 9.0;
            double variance = 0.0;
            for (const double v : samples) variance += (v - mean) * (v - mean) / 9.0;
            sumOfDeviations += std::sqrt(variance);
            ++windows;
        }
    }
    return sumOfDeviations / static_cast<double>(windows);
}

} // namespace

TEST(MeasureStage, ImportedObjectsMeasuredInADeconvolvedPlane) {
    TempDirectory dir;
    fs::create_directories(dir.path());
    const fs::path slide = testing_support::writeTestSlide(dir.path() / "slide.tif", kWidth, kHeight);
    const std::string mask = (dir.path() / "mask.tif").u8string();
    testing_support::writeTestMask(fs::u8path(mask), kWidth, kHeight, DataType::UInt16, [](int64_t x, int64_t y) {
        for (size_t i = 0; i < regions().size(); ++i) {
            if (regions()[i].contains(Point64{x, y})) return static_cast<int64_t>(i) + 1;
        }
        return int64_t{0};
    });
    const Configuration config =
        ConfigurationBuilder(Configuration::defaults()).tileSize(64, 64).tileSizeFromSlide(false).build();
    const WorkspacePtr workspace =
        Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
    const LayerId cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());

    StageDefinition importing("import");
    importing.writesLayer(cells).importsFile(ImportKind::LabelMask, mask.c_str());
    StageRunner(*workspace, workspace->stages().declare(importing)).run();

    PipelineSpec stains;
    stains.operation("pixel.stain_deconvolution", OperationParameters());
    PipelineSpec chain = stains;
    chain.operation("measure.intensity",
                    makeMeasureIntensity(
                        MeasureIntensityParameters().objects("objects").maximumObjectSizePx(100).prefix("stain"))
                        ->parameters());
    // A second measurement of the passed-through planes: its halo makes the tiles of the
    // first overlap, whose repeated, equal assertions the store takes as one.
    chain.operation("measure.intensity",
                    makeMeasureIntensity(
                        MeasureIntensityParameters().objects("objects").maximumObjectSizePx(100).prefix("then"))
                        ->parameters());
    StageDefinition measure("measure");
    measure.readsLayerAsRaster("objects", cells, LayerRasterContent::ObjectAnchor).annotatesLayer(cells).pipeline(chain);
    const StageId stage = workspace->stages().declare(measure);
    StageRunner runner(*workspace, stage);
    runner.run();
    EXPECT_EQ(workspace->stages().status(stage), StageStatus::Complete);
    EXPECT_EQ(runner.objectsWritten(), 0);

    // The stain planes themselves, from a run of the first operation alone.
    PlaneSink reference;
    Pipeline pipeline(workspace->scene(), config, stains);
    pipeline.rasterSink(&reference);
    pipeline.run(nullptr, CancellationToken());
    ASSERT_EQ(reference.planes.size(), 2u);

    const AnnotationStore& notes = workspace->store()->annotations();
    int32_t objects = 0;
    const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(cells));
    while (cursor->next()) {
        const ObjectRecord& object = cursor->current();
        const Rect64 box = object.boundingBox();
        ASSERT_NE(std::find(regions().begin(), regions().end(), box), regions().end());
        ++objects;
        ASSERT_EQ(notes.assertedMeasurementCount(object.id()), 16);
        for (int32_t p = 0; p < 2; ++p) {
            double sum = 0.0, squares = 0.0;
            double minimum = std::numeric_limits<double>::infinity();
            double maximum = -minimum;
            for (int64_t y = box.y; y < box.bottom(); ++y) {
                for (int64_t x = box.x; x < box.right(); ++x) {
                    const double v = reference.planes[static_cast<size_t>(p)][static_cast<size_t>(y * kWidth + x)];
                    sum += v;
                    squares += v * v;
                    minimum = std::min(minimum, v);
                    maximum = std::max(maximum, v);
                }
            }
            const auto n = static_cast<double>(box.width * box.height);
            const double mean = sum / n;
            ASSERT_LT(minimum, maximum);
            // In name order: max, mean, min, stddev.
            const std::string name = "stain.intensity." + std::to_string(p);
            const std::pair<std::string, double> want[] = {
                {name + ".max", maximum},
                {name + ".mean", mean},
                {name + ".min", minimum},
                {name + ".stddev", std::sqrt(std::max(0.0, squares / n - mean * mean))}};
            for (int32_t i = 0; i < 4; ++i) {
                const Measurement got = notes.assertedMeasurementAt(object.id(), p * 4 + i);
                EXPECT_STREQ(got.name(), want[i].first.c_str());
                EXPECT_NEAR(got.value(), want[i].second, 1e-9) << want[i].first;
                EXPECT_EQ(got.unit(), MeasurementUnit::Intensity);
                EXPECT_EQ(notes.measurementAssertedBy(object.id(), p * 4 + i), stage);
                const Measurement again = notes.assertedMeasurementAt(object.id(), 8 + p * 4 + i);
                EXPECT_EQ(again.name(), "then" + want[i].first.substr(5));
                EXPECT_EQ(again.value(), got.value());
            }
        }
    }
    EXPECT_EQ(objects, 3);
    workspace->close();
}

TEST(MeasureStage, ImportedObjectsGetTextureInADeconvolvedPlane) {
    TempDirectory dir;
    fs::create_directories(dir.path());
    const fs::path slide = testing_support::writeTestSlide(dir.path() / "slide.tif", kWidth, kHeight);
    const std::string mask = (dir.path() / "mask.tif").u8string();
    testing_support::writeTestMask(fs::u8path(mask), kWidth, kHeight, DataType::UInt16, [](int64_t x, int64_t y) {
        for (size_t i = 0; i < regions().size(); ++i) {
            if (regions()[i].contains(Point64{x, y})) return static_cast<int64_t>(i) + 1;
        }
        return int64_t{0};
    });
    const Configuration config =
        ConfigurationBuilder(Configuration::defaults()).tileSize(64, 64).tileSizeFromSlide(false).build();
    const WorkspacePtr workspace =
        Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
    const LayerId cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());

    StageDefinition importing("import");
    importing.writesLayer(cells).importsFile(ImportKind::LabelMask, mask.c_str());
    StageRunner(*workspace, workspace->stages().declare(importing)).run();

    PipelineSpec stains;
    stains.operation("pixel.stain_deconvolution", OperationParameters());
    PipelineSpec chain = stains;
    chain.operation("measure.texture", makeMeasureTexture(MeasureTextureParameters()
                                                              .objects("objects")
                                                              .maximumObjectSizePx(100)
                                                              .features("Entropy,LocalStdDev")
                                                              .windowPx(3)
                                                              .prefix("stain"))
                                           ->parameters());
    StageDefinition measure("measure");
    measure.readsLayerAsRaster("objects", cells, LayerRasterContent::ObjectAnchor).annotatesLayer(cells).pipeline(chain);
    const StageId stage = workspace->stages().declare(measure);
    StageRunner runner(*workspace, stage);
    runner.run();
    EXPECT_EQ(workspace->stages().status(stage), StageStatus::Complete);
    EXPECT_EQ(runner.objectsWritten(), 0);

    // The stain planes themselves, from a run of the first operation alone.
    PlaneSink reference;
    Pipeline pipeline(workspace->scene(), config, stains);
    pipeline.rasterSink(&reference);
    pipeline.run(nullptr, CancellationToken());
    ASSERT_EQ(reference.planes.size(), 2u);

    const AnnotationStore& notes = workspace->store()->annotations();
    int32_t objects = 0;
    const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(cells));
    while (cursor->next()) {
        const ObjectRecord& object = cursor->current();
        const Rect64 box = object.boundingBox();
        ASSERT_NE(std::find(regions().begin(), regions().end(), box), regions().end());
        ++objects;
        ASSERT_EQ(notes.assertedMeasurementCount(object.id()), 4);
        for (int32_t p = 0; p < 2; ++p) {
            const std::vector<double>& plane = reference.planes[static_cast<size_t>(p)];
            double minimum = std::numeric_limits<double>::infinity();
            double maximum = -minimum;
            for (int64_t y = box.y; y < box.bottom(); ++y) {
                for (int64_t x = box.x; x < box.right(); ++x) {
                    const double v = plane[static_cast<size_t>(y * kWidth + x)];
                    minimum = std::min(minimum, v);
                    maximum = std::max(maximum, v);
                }
            }
            ASSERT_LT(minimum, maximum);
            // In name order: entropy, localStdDev.
            const std::string name = "stain.texture." + std::to_string(p);
            const Measurement entropy = notes.assertedMeasurementAt(object.id(), p * 2);
            EXPECT_EQ(entropy.name(), name + ".entropy");
            EXPECT_EQ(entropy.unit(), MeasurementUnit::Dimensionless);
            EXPECT_GE(entropy.value(), 0.0);
            EXPECT_LE(entropy.value(), 3.0); // of 8 levels
            const Measurement deviation = notes.assertedMeasurementAt(object.id(), p * 2 + 1);
            EXPECT_EQ(deviation.name(), name + ".localStdDev");
            EXPECT_EQ(deviation.unit(), MeasurementUnit::Intensity);
            // The sliding sums round by the object's range, so the tolerance has a share of it.
            EXPECT_NEAR(deviation.value(), meanWindowDeviation(plane, box), 1e-9 + 1e-7 * (maximum - minimum))
                << name;
            EXPECT_GT(deviation.value(), 0.0);
            for (int32_t i = 0; i < 2; ++i) {
                EXPECT_EQ(notes.measurementAssertedBy(object.id(), p * 2 + i), stage);
            }
        }
    }
    EXPECT_EQ(objects, 3);
    workspace->close();
}

// Nuclei with dots in two of them: the discs of writeDottedBlobSlide are segmented as
// dark objects, and their dots, brighter than the disc but below the threshold, are counted in the grey plane.
TEST(SpotsStage, CountsAreStoredOnTheLayer) {
    TempDirectory dir;
    fs::create_directories(dir.path());
    const fs::path slide = testing_support::writeDottedBlobSlide(dir.path() / "slide.tif", kWidth, kHeight);
    const Configuration config =
        ConfigurationBuilder(Configuration::defaults()).tileSize(64, 64).tileSizeFromSlide(false).build();
    const WorkspacePtr workspace =
        Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
    const LayerId nuclei = workspace->layerLifecycle().declareSemantic("nuclei", workspace->layers().pixelLayer());

    PipelineSpec grey;
    grey.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    PipelineSpec discs = grey;
    discs.operation("pixel.threshold_fixed",
                    OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    discs.operation("segment.connected_components", OperationParameters());
    StageDefinition segmenting("nuclei");
    segmenting.writesLayer(nuclei).pipeline(discs);
    StageRunner(*workspace, workspace->stages().declare(segmenting)).run();

    PipelineSpec chain = grey;
    chain.operation("measure.spots", makeMeasureSpots(MeasureSpotsParameters()
                                                          .objects("nuclei")
                                                          .sigmaMinPx(1.5)
                                                          .sigmaMaxPx(1.5)
                                                          .polarity(BlobPolarity::Bright)
                                                          .minimumDistancePx(3)
                                                          .minimumValue(10.0)
                                                          .maximumObjectSizePx(60)
                                                          .prefix("sp"))
                                         ->parameters());
    StageDefinition measure("spots");
    measure.readsLayerAsRaster("nuclei", nuclei, LayerRasterContent::ObjectAnchor)
        .annotatesLayer(nuclei)
        .pipeline(chain);
    const StageId stage = workspace->stages().declare(measure);
    StageRunner runner(*workspace, stage);
    runner.run();
    EXPECT_EQ(workspace->stages().status(stage), StageStatus::Complete);
    EXPECT_EQ(runner.objectsWritten(), 0);

    const AnnotationStore& notes = workspace->store()->annotations();
    std::map<std::pair<int64_t, int64_t>, double> counts; // by disc centre, row first
    const CursorPtr cursor = workspace->store()->objects().query(ObjectQuery().layer(nuclei));
    while (cursor->next()) {
        const ObjectRecord& object = cursor->current();
        const Rect64 box = object.boundingBox();
        ASSERT_EQ(box.width, 41); // a disc of radius 20, whole
        ASSERT_EQ(box.height, 41);
        // In name order: count, peak.mean where there is a spot, peak.sum.
        const int32_t figures = notes.assertedMeasurementCount(object.id());
        ASSERT_GE(figures, 2);
        const Measurement count = notes.assertedMeasurementAt(object.id(), 0);
        EXPECT_EQ(count.name(), std::string("sp.spots.0.count"));
        EXPECT_EQ(count.unit(), MeasurementUnit::Dimensionless);
        EXPECT_EQ(notes.measurementAssertedBy(object.id(), 0), stage);
        const Measurement sum = notes.assertedMeasurementAt(object.id(), figures - 1);
        EXPECT_EQ(sum.name(), std::string("sp.spots.0.peak.sum"));
        EXPECT_EQ(sum.unit(), MeasurementUnit::Intensity);
        EXPECT_NEAR(sum.value(), 100.0 * count.value(), 1e-3); // the grey of a dot
        ASSERT_EQ(figures, count.value() > 0.0 ? 3 : 2);
        if (figures == 3) {
            const Measurement mean = notes.assertedMeasurementAt(object.id(), 1);
            EXPECT_EQ(mean.name(), std::string("sp.spots.0.peak.mean"));
            EXPECT_NEAR(mean.value(), 100.0, 1e-3);
        }
        counts[{box.y + 20, box.x + 20}] = count.value();
    }
    // The middle disc of the top row lies across the tile seam at column 128, with a dot on it.
    const std::map<std::pair<int64_t, int64_t>, double> want{
        {{32, 42}, 3.0},  {{32, 128}, 3.0},  {{32, 213}, 0.0},  {{96, 42}, 0.0},  {{96, 128}, 0.0},
        {{96, 213}, 0.0}, {{160, 42}, 0.0}, {{160, 128}, 0.0}, {{160, 213}, 0.0}};
    EXPECT_EQ(counts, want);
    workspace->close();
}

// The default planes of pixel.texture in a stored raster, read back over the whole slide.
TEST(TextureStage, ADefaultTextureRasterIsStoredAndReadBack) {
    TempDirectory dir;
    fs::create_directories(dir.path());
    // Dark discs of radius 20 on white, one of them centred at (128, 96).
    const fs::path slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", kWidth, kHeight);
    const Configuration config =
        ConfigurationBuilder(Configuration::defaults()).tileSize(64, 64).tileSizeFromSlide(false).build();
    const WorkspacePtr workspace =
        Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);

    constexpr int32_t kPlanes = 6;
    const RasterId raster =
        workspace->store()->rasters().declare(RasterDeclaration("texture", DataType::Float32, kPlanes));
    PipelineSpec chain;
    chain.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    // The grey plane is Float32, which has no type range for the grey levels to span.
    chain.operation("pixel.texture", makePixelTexture(PixelTextureParameters().range(0.0, 255.0))->parameters());
    StageDefinition definition("texture");
    definition.writesRaster(raster).pipeline(chain);
    const StageId stage = workspace->stages().declare(definition);
    StageRunner(*workspace, stage).run();
    ASSERT_EQ(workspace->stages().status(stage), StageStatus::Complete);
    ASSERT_EQ(workspace->store()->rasters().writtenAtLevel(raster), 0);

    constexpr size_t kPixels = size_t{kWidth} * kHeight;
    std::vector<float> samples(kPixels * kPlanes, -1.0f);
    std::vector<BlockPlane> planes;
    for (size_t p = 0; p < size_t{kPlanes}; ++p) {
        planes.push_back(BlockPlane{samples.data() + p * kPixels, DataType::Float32,
                                    kWidth * static_cast<int64_t>(sizeof(float)), 0});
    }
    BlockView view(kWidth, kHeight, Rect64{0, 0, kWidth, kHeight}, 0, planes.data(), kPlanes);
    workspace->store()->rasters().sourceFor(raster)->fillTile(view);
    const auto at = [&samples](size_t plane, size_t x, size_t y) {
        return samples[plane * kPixels + y * kWidth + x];
    };

    // In the canonical order: angularSecondMoment, contrast, inverseDifferenceMoment and entropy
    // of haralick, then entropy and localStdDev. The background is flat, and no disc is within
    // the window's reach of (85, 64).
    const float background[kPlanes] = {1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    for (size_t p = 0; p < 5; ++p) {
        EXPECT_EQ(at(p, 85, 64), background[p]) << "plane " << p;
    }
    // On float samples the deviation of a flat window is 0 up to the rounding of its sums.
    EXPECT_NEAR(at(5, 85, 64), background[5], 1e-7 * 255.0);
    // The rim of the middle disc.
    EXPECT_LT(at(0, 148, 96), 1.0f);
    EXPECT_GT(at(1, 148, 96), 0.0f);
    EXPECT_LT(at(2, 148, 96), 1.0f);
    for (size_t p = 3; p < size_t{kPlanes}; ++p) {
        EXPECT_GT(at(p, 148, 96), 0.0f) << "plane " << p;
    }
    workspace->close();
}

// The figures of a stage that annotates no layer would be stored where describeWorkspace()
// lists them under none, so the stage is refused before anything is written.
TEST(MeasureStage, AStageThatAnnotatesNoLayerIsRefused) {
    TempDirectory dir;
    fs::create_directories(dir.path());
    const fs::path slide = testing_support::writeTestSlide(dir.path() / "slide.tif", kWidth, kHeight);
    const std::string mask = (dir.path() / "mask.tif").u8string();
    testing_support::writeTestMask(fs::u8path(mask), kWidth, kHeight, DataType::UInt16, [](int64_t x, int64_t y) {
        return regions()[0].contains(Point64{x, y}) ? int64_t{1} : int64_t{0};
    });
    const WorkspacePtr workspace = Workspace::create((dir.path() / "ws").u8string().c_str(),
                                                     slide.u8string().c_str(), 0, Configuration::defaults());
    const LayerId cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
    StageDefinition importing("import");
    importing.writesLayer(cells).importsFile(ImportKind::LabelMask, mask.c_str());
    StageRunner(*workspace, workspace->stages().declare(importing)).run();

    PipelineSpec chain;
    chain.operation("measure.intensity",
                    makeMeasureIntensity(MeasureIntensityParameters().objects("objects").maximumObjectSizePx(30))
                        ->parameters());
    StageDefinition measure("measure");
    measure.readsLayerAsRaster("objects", cells, LayerRasterContent::ObjectAnchor).pipeline(chain);
    const StageId stage = workspace->stages().declare(measure);
    try {
        StageRunner(*workspace, stage).run();
        ADD_FAILURE() << "no StageError";
    } catch (const StageError& e) {
        const std::string what = e.what();
        EXPECT_STREQ(e.stageName(), "measure");
        EXPECT_STREQ(e.operationName(), "measure.intensity");
        for (const char* text : {"stage \"measure\"", "\"measure.intensity\"", "annotatesLayer"}) {
            EXPECT_NE(what.find(text), std::string::npos) << what;
        }
    }
    EXPECT_EQ(workspace->stages().status(stage), StageStatus::Pending);
    EXPECT_EQ(workspace->store()->annotations().assertedMeasurementColumnCount(), 0);

    // An operation that only reads an ObjectAnchor raster asserts nothing and needs no declaration.
    PipelineSpec reading;
    reading.operation("pixel.from_auxiliary", OperationParameters().setString("auxiliaryName", "objects")
                                                     .setString("outputType", "Int64"));
    const RasterId anchors = workspace->store()->rasters().declare(RasterDeclaration("anchors", DataType::Int64, 1));
    StageDefinition copying("copy");
    copying.readsLayerAsRaster("objects", cells, LayerRasterContent::ObjectAnchor)
        .writesRaster(anchors)
        .pipeline(reading);
    const StageId copy = workspace->stages().declare(copying);
    StageRunner(*workspace, copy).run();
    EXPECT_EQ(workspace->stages().status(copy), StageStatus::Complete);

    // Declared, the same stage runs.
    measure.annotatesLayer(cells);
    const StageId declared = workspace->stages().declare(measure);
    StageRunner(*workspace, declared).run();
    EXPECT_EQ(workspace->stages().status(declared), StageStatus::Complete);
    workspace->close();
}
