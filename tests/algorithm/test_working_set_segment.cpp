// Requirements: UR-EXE-2, UR-ALG-8, UR-SEG-1, UR-SEG-2, UR-SEG-8, UR-SEG-9, UR-SEG-11, UR-SEG-12, UR-SEG-13, UR-SEG-14, UR-SEG-15, UR-SEG-16, UR-SEG-17, UR-SEG-18, UR-SEG-19, UR-SEG-21
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/measure/measure_intensity.hpp>
#include <slideio/processor/algorithm/measure/measure_spots.hpp>
#include <slideio/processor/algorithm/measure/measure_texture.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <algorithm/detail/sample_codec.hpp>
#include <algorithm/support/allocation_meter.hpp>
#include <algorithm/support/working_set_check.hpp>
#include <pipeline/detail/operation_context_state.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

using ts::expectApplyBounded;

// A plane-0 mask over the halo'd tile, by halo'd pixel coordinates.
struct Mask {
    const char* name;
    std::function<bool(int64_t x, int64_t y)> foreground;
};

// Masks that maximise what segmentation allocates: the most regions (one per
// pixel of a checkerboard or of a sparse grid), the most rings (a solid region
// with a hole at every other pixel), the most vertices per region (stripes,
// diagonals) and the trivial ones.
const std::vector<Mask>& adversarialMasks() {
    static const std::vector<Mask> masks = {
        {"checkerboard", [](int64_t x, int64_t y) { return (x + y) % 2 == 0; }},
        {"isolated pixels", [](int64_t x, int64_t y) { return x % 2 == 0 && y % 2 == 0; }},
        {"one-pixel holes", [](int64_t x, int64_t y) { return !(x % 2 == 1 && y % 2 == 1); }},
        {"rows", [](int64_t, int64_t y) { return y % 2 == 0; }},
        {"columns", [](int64_t x, int64_t) { return x % 2 == 0; }},
        {"diagonals", [](int64_t x, int64_t y) { return (x + y) % 3 == 0; }},
        {"joined diagonals", [](int64_t x, int64_t y) { return (x + y) % 3 == 0 || x == 1; }},
        {"comb", [](int64_t x, int64_t y) { return y % 2 == 0 || x == 1; }},
        {"staircase", [](int64_t x, int64_t y) { return (x / 2 + y) % 2 == 0; }},
        {"solid", [](int64_t, int64_t) { return true; }},
        {"empty", [](int64_t, int64_t) { return false; }},
    };
    return masks;
}

// Plane 0 as the mask, then @p intensityPlanes Float64 planes. With
// @p interior, the mask is cleared within 3 pixels of the edge, so no object
// touches the tile's edge: each is a finished object, record and all, rather
// than a seam fragment.
std::vector<std::vector<uint8_t>> planesOf(const Mask& mask, int64_t width, int64_t height, int32_t intensityPlanes,
                                           bool interior) {
    std::vector<std::vector<uint8_t>> planes;
    std::vector<uint8_t> plane0(static_cast<size_t>(width * height));
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const bool inside = !interior || (x >= 3 && y >= 3 && x < width - 3 && y < height - 3);
            plane0[static_cast<size_t>(y * width + x)] = inside && mask.foreground(x, y) ? 1 : 0;
        }
    }
    planes.push_back(std::move(plane0));
    for (int32_t p = 0; p < intensityPlanes; ++p) {
        std::vector<uint8_t> plane(static_cast<size_t>(width * height) * sizeof(double));
        for (int64_t i = 0; i < width * height; ++i) {
            const double v = static_cast<double>((i * 7 + p) % 101);
            std::memcpy(&plane[static_cast<size_t>(i) * sizeof(double)], &v, sizeof(double));
        }
        planes.push_back(std::move(plane));
    }
    return planes;
}

OperationPtr connectedComponents(Connectivity connectivity, bool extractHoles,
                                 const MeasurementSelection& measurements = MeasurementSelection::standard()) {
    return makeConnectedComponents(ConnectedComponentsParameters()
                                       .connectivity(connectivity)
                                       .extractHoles(extractHoles)
                                       .measurements(measurements));
}

// Area and PlaneMean: every input plane is measured, plane 0 included.
MeasurementSelection areaAndPlaneMean() {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area).add(MeasurementKind::PlaneMean);
    return selection;
}

// Every kind: the most names an object carries, the integrated ones included.
MeasurementSelection allKinds() {
    return MeasurementSelection().addAll();
}

// The body of ConnectedComponentsBoundedOnAdversarialMasks, with @p measurements.
void expectConnectedComponentsBoundedOnAdversarialMasks(const MeasurementSelection& measurements) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        const int64_t haloSide = tile;
        for (const Mask& mask : adversarialMasks()) {
            for (const bool interior : {false, true}) {
                for (const int32_t intensityPlanes : {0, 1, 3}) {
                    std::vector<DataType> types{DataType::Byte};
                    types.insert(types.end(), static_cast<size_t>(intensityPlanes), DataType::Float64);
                    const std::vector<std::vector<uint8_t>> planes =
                        planesOf(mask, haloSide, haloSide, intensityPlanes, interior);
                    for (const Connectivity connectivity :
                         {Connectivity::FourConnected, Connectivity::EightConnected}) {
                        for (const bool extractHoles : {true, false}) {
                            const OperationPtr op = connectedComponents(connectivity, extractHoles, measurements);
                            const int64_t peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile,
                                                                             ts::WorkingSetCall::Apply);
                            const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                            EXPECT_LE(peak, declared)
                                << mask.name << (interior ? ", kept inside" : "") << ", tile " << tile << ", "
                                << intensityPlanes << " measured planes, "
                                << (connectivity == Connectivity::EightConnected ? "8" : "4") << "-connected, "
                                << (extractHoles ? "holes kept" : "holes removed") << ", "
                                << measurements.count() << " kinds: measured " << peak << ", declared "
                                << declared;
                        }
                    }
                }
            }
        }
    }
}

} // namespace

TEST(WorkingSetSegment, ConnectedComponentsBoundedOnThePattern) {
    for (const Connectivity connectivity : {Connectivity::FourConnected, Connectivity::EightConnected}) {
        const auto make = [connectivity] { return connectedComponents(connectivity, true); };
        expectApplyBounded("segment.connected_components", make, {DataType::Byte});
        expectApplyBounded("segment.connected_components", make, {DataType::Byte, DataType::Float32});
        expectApplyBounded("segment.connected_components", make,
                           {DataType::UInt16, DataType::Float64, DataType::Int8, DataType::UInt64});
        for (const DataType type : ts::kAllDataTypes) {
            expectApplyBounded("segment.connected_components", make, {type});
        }
    }
}

// The declaration covers the worst masks with up to three measured planes,
// each object emitted as a seam fragment (the masks reach the tile's edge) or
// as a finished object (the masks kept inside).
TEST(WorkingSetSegment, ConnectedComponentsBoundedOnAdversarialMasks) {
    expectConnectedComponentsBoundedOnAdversarialMasks(MeasurementSelection::standard());
}

// PlaneMean adds a partial per object and input plane, up to four, beside the
// measured planes' own: the same masks with "Area,PlaneMean".
TEST(WorkingSetSegment, ConnectedComponentsPlaneMeanBoundedOnAdversarialMasks) {
    expectConnectedComponentsBoundedOnAdversarialMasks(areaAndPlaneMean());
}

TEST(WorkingSetSegment, ConnectedComponentsIntegratedBoundedOnAdversarialMasks) {
    expectConnectedComponentsBoundedOnAdversarialMasks(allKinds());
}

TEST(WorkingSetSegment, CatalogMirrorsConnectedComponents) {
    const OperationPtr op = makeConnectedComponents(ConnectedComponentsParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.connected_components"),
              op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.connected_components"), op->workingSetBytesPerTile());
    // The catalog's figure is the default selection's, which has no PlaneMean;
    // an instance that selects it declares more.
    const OperationPtr planeMean =
        makeConnectedComponents(ConnectedComponentsParameters().measurements(areaAndPlaneMean()));
    EXPECT_GT(planeMean->workingSetBytesPerLevelPixel(),
              catalog.workingSetBytesPerLevelPixel("segment.connected_components"));
}

// One small object finished whole, with three measured planes and every
// measurement in micrometres too: what does not scale with the tile, two
// records and their measurement names, is within the per-call figure alone.
TEST(WorkingSetSegment, ConnectedComponentsPerCallCoversOneSmallObject) {
    const Mask square{"square", [](int64_t x, int64_t y) { return x >= 3 && x < 5 && y >= 3 && y < 5; }};
    for (const Connectivity connectivity : {Connectivity::FourConnected, Connectivity::EightConnected}) {
        const OperationPtr op = connectedComponents(connectivity, true);
        const std::vector<DataType> types{DataType::Byte, DataType::Float64, DataType::Float64, DataType::Float64};
        const std::vector<std::vector<uint8_t>> planes = planesOf(square, 8, 8, 3, false);
        const int64_t peak = ts::measureWorkingSetPeakOn(*op, types, planes, 6, 6, ts::WorkingSetCall::Apply);
        EXPECT_LE(peak, op->workingSetBytesPerTile()) << "measured " << peak;
    }
}

// The detector's arrays per halo'd pixel and one object at a time: the most
// maxima (one at every other pixel), few, none, and the deepest window (a ramp
// falling along the rows and columns), with three measured planes.
TEST(WorkingSetSegment, LocalMaximaDeclarationBoundsTheMeasuredPeak) {
    const struct {
        const char* name;
        std::function<double(int64_t x, int64_t y)> value;
    } responses[] = {
        {"peak at every other pixel", [](int64_t x, int64_t y) { return x % 2 == 0 && y % 2 == 0 ? 5.0 : 1.0; }},
        {"sparse peaks", [](int64_t x, int64_t y) { return x % 40 == 20 && y % 40 == 20 ? 5.0 : 0.0; }},
        {"falling ramp", [](int64_t x, int64_t y) { return 100000.0 - static_cast<double>(x + y); }},
        {"empty", [](int64_t, int64_t) { return 0.0; }},
    };
    const std::vector<DataType> types(4, DataType::Float64);
    for (const MeasurementSelection& measurements :
         {MeasurementSelection::geometryOnly(), areaAndPlaneMean(), allKinds()}) {
        for (const int32_t distance : {1, 5, 40}) {
            const OperationPtr op = makeLocalMaxima(
                LocalMaximaParameters().minimumDistancePx(distance).measurements(measurements));
            for (const int64_t tile : {int64_t{6}, ts::kWorkingSetTileSizes[0], ts::kWorkingSetTileSizes[1]}) {
                const int64_t side = tile + 2 * int64_t{distance};
                for (const auto& response : responses) {
                    std::vector<std::vector<uint8_t>> planes(
                        4, std::vector<uint8_t>(static_cast<size_t>(side * side) * sizeof(double)));
                    for (size_t p = 0; p < planes.size(); ++p) {
                        for (int64_t i = 0; i < side * side; ++i) {
                            const double v = p == 0 ? response.value(i % side, i / side)
                                                    : static_cast<double>((i * 7 + static_cast<int64_t>(p)) % 101);
                            std::memcpy(&planes[p][static_cast<size_t>(i) * sizeof(double)], &v, sizeof(double));
                        }
                    }
                    const int64_t peak =
                        ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply);
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    EXPECT_LE(peak, declared) << response.name << ", distance " << distance << ", tile " << tile
                                              << ", " << measurements.count() << " kinds: measured " << peak
                                              << ", declared " << declared;
                }
            }
        }
    }
    const OperationPtr op = makeLocalMaxima(LocalMaximaParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.local_maxima"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.local_maxima"), op->workingSetBytesPerTile());
    expectApplyBounded("segment.local_maxima", [] { return makeLocalMaxima(LocalMaximaParameters()); },
                       {DataType::Float16, DataType::UInt64});
}

namespace {

// Label rasters that maximise what contour tracing allocates: the most
// regions and vertices (four values meeting at every pixel corner, or every
// pixel its own value), the most rings in one region (a region with a hole,
// or an island of another value, at every other pixel), the most vertices per
// region (stripes, diagonals, a staircase) and the trivial ones.
struct LabelRaster {
    const char* name;
    std::function<int32_t(int64_t x, int64_t y)> value;
};

const std::vector<LabelRaster>& adversarialLabelRasters() {
    static const std::vector<LabelRaster> rasters = {
        {"checkerboard of four values",
         [](int64_t x, int64_t y) { return static_cast<int32_t>(1 + x % 2 + 2 * (y % 2)); }},
        {"every pixel its own value", [](int64_t x, int64_t y) { return static_cast<int32_t>(1 + x + 1000 * y); }},
        {"checkerboard of two values", [](int64_t x, int64_t y) { return static_cast<int32_t>(1 + (x + y) % 2); }},
        {"checkerboard with zero", [](int64_t x, int64_t y) { return (x + y) % 2 == 0 ? 1 : 0; }},
        {"diagonals of four values", [](int64_t x, int64_t y) { return static_cast<int32_t>(1 + (x + y) % 4); }},
        {"one-pixel islands", [](int64_t x, int64_t y) {
             return x % 2 == 1 && y % 2 == 1 ? static_cast<int32_t>(2 + (x + 3 * y) % 5) : 1;
         }},
        {"one-pixel holes", [](int64_t x, int64_t y) { return x % 2 == 1 && y % 2 == 1 ? 0 : 1; }},
        {"rows of three values", [](int64_t, int64_t y) { return static_cast<int32_t>(1 + y % 3); }},
        {"columns of three values", [](int64_t x, int64_t) { return static_cast<int32_t>(1 + x % 3); }},
        {"comb", [](int64_t x, int64_t y) { return y % 2 == 0 || x == 1 ? 1 : 2; }},
        {"staircase", [](int64_t x, int64_t y) { return static_cast<int32_t>(1 + (x / 2 + y) % 3); }},
        {"solid", [](int64_t, int64_t) { return 7; }},
        {"empty", [](int64_t, int64_t) { return 0; }},
    };
    return rasters;
}

// One Int32 plane of @p raster; with @p interior, 0 within 3 pixels of the
// edge, so every region is a finished object rather than a seam fragment.
std::vector<std::vector<uint8_t>> labelPlaneOf(const LabelRaster& raster, int64_t width, int64_t height,
                                               bool interior) {
    std::vector<uint8_t> plane(static_cast<size_t>(width * height) * sizeof(int32_t));
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const bool inside = !interior || (x >= 3 && y >= 3 && x < width - 3 && y < height - 3);
            const int32_t v = inside ? raster.value(x, y) : 0;
            std::memcpy(&plane[static_cast<size_t>(y * width + x) * sizeof(int32_t)], &v, sizeof(int32_t));
        }
    }
    return {plane};
}

} // namespace

TEST(WorkingSetSegment, ContoursBoundedOnThePattern) {
    for (const bool includeHoles : {true, false}) {
        const auto make = [includeHoles] { return makeContourExtraction(ContourParameters().includeHoles(includeHoles)); };
        for (const DataType type : {DataType::Byte, DataType::Int8, DataType::UInt16, DataType::Int16, DataType::UInt32,
                                    DataType::Int32, DataType::Float32}) {
            expectApplyBounded("segment.contours", make, {type});
        }
    }
}

// The declaration covers the worst label rasters, each region emitted as a seam
// fragment (the rasters reach the tile's edge) or as a finished object (the
// rasters kept inside).
TEST(WorkingSetSegment, ContoursBoundedOnAdversarialLabelRasters) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        const int64_t haloSide = tile;
        for (const LabelRaster& raster : adversarialLabelRasters()) {
            for (const bool interior : {false, true}) {
                const std::vector<std::vector<uint8_t>> planes = labelPlaneOf(raster, haloSide, haloSide, interior);
                for (const bool includeHoles : {true, false}) {
                    const OperationPtr op = makeContourExtraction(ContourParameters().includeHoles(includeHoles));
                    const int64_t peak = ts::measureWorkingSetPeakOn(*op, {DataType::Int32}, planes, tile, tile,
                                                                     ts::WorkingSetCall::Apply);
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    EXPECT_LE(peak, declared) << raster.name << (interior ? ", kept inside" : "") << ", tile "
                                              << tile << ", " << (includeHoles ? "holes kept" : "holes removed")
                                              << ": measured " << peak << ", declared " << declared;
                }
            }
        }
    }
}

// The same worst rasters under each value mode, with the value measured under a
// name too long for a string to hold in place.
TEST(WorkingSetSegment, ContoursValueParametersBounded) {
    const std::string name(300, 'v');
    const LabelRaster square{"square", [](int64_t x, int64_t y) { return x >= 3 && x < 5 && y >= 3 && y < 5 ? 3 : 0; }};
    for (const ValueMode mode : {ValueMode::Distinct, ValueMode::Foreground}) {
        const OperationPtr op =
            makeContourExtraction(ContourParameters().valueMode(mode).valueMeasurement(name.c_str()));
        for (const int64_t tile : ts::kWorkingSetTileSizes) {
            for (const LabelRaster& raster : adversarialLabelRasters()) {
                for (const bool interior : {false, true}) {
                    const int64_t peak =
                        ts::measureWorkingSetPeakOn(*op, {DataType::Int32}, labelPlaneOf(raster, tile, tile, interior),
                                                    tile, tile, ts::WorkingSetCall::Apply);
                    EXPECT_LE(peak, ts::declaredWorkingSet(*op, tile, tile))
                        << raster.name << (interior ? ", kept inside" : "") << ", tile " << tile;
                }
            }
        }
        const int64_t peak = ts::measureWorkingSetPeakOn(*op, {DataType::Int32}, labelPlaneOf(square, 8, 8, false), 6,
                                                         6, ts::WorkingSetCall::Apply);
        EXPECT_LE(peak, op->workingSetBytesPerTile()) << "measured " << peak;
    }
}

TEST(WorkingSetSegment, CatalogMirrorsContours) {
    const OperationPtr op = makeContourExtraction(ContourParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.contours"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.contours"), op->workingSetBytesPerTile());
}

// One small object finished whole, its measurements in micrometres too: what
// does not scale with the tile is within the per-call figure alone.
TEST(WorkingSetSegment, ContoursPerCallCoversOneSmallObject) {
    const LabelRaster square{"square", [](int64_t x, int64_t y) { return x >= 3 && x < 5 && y >= 3 && y < 5 ? 3 : 0; }};
    const OperationPtr op = makeContourExtraction(ContourParameters());
    const int64_t peak = ts::measureWorkingSetPeakOn(*op, {DataType::Int32}, labelPlaneOf(square, 8, 8, false), 6, 6,
                                                     ts::WorkingSetCall::Apply);
    EXPECT_LE(peak, op->workingSetBytesPerTile()) << "measured " << peak;
}

namespace {

// Plane 0 of @p value as Float64, then @p intensityPlanes Float64 planes; 0
// within @p margin pixels of the edge.
std::vector<std::vector<uint8_t>> valuePlanesOf(const std::function<double(int64_t x, int64_t y)>& value,
                                                int64_t width, int64_t height, int32_t intensityPlanes,
                                                int64_t margin) {
    std::vector<std::vector<uint8_t>> planes;
    std::vector<uint8_t> plane0(static_cast<size_t>(width * height) * sizeof(double));
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const bool inside = x >= margin && y >= margin && x < width - margin && y < height - margin;
            const double v = inside ? value(x, y) : 0.0;
            std::memcpy(&plane0[static_cast<size_t>(y * width + x) * sizeof(double)], &v, sizeof(double));
        }
    }
    planes.push_back(std::move(plane0));
    for (int32_t p = 0; p < intensityPlanes; ++p) {
        std::vector<uint8_t> plane(static_cast<size_t>(width * height) * sizeof(double));
        for (int64_t i = 0; i < width * height; ++i) {
            const double v = static_cast<double>((i * 7 + p) % 101);
            std::memcpy(&plane[static_cast<size_t>(i) * sizeof(double)], &v, sizeof(double));
        }
        planes.push_back(std::move(plane));
    }
    return planes;
}

// An Int64 anchor raster bound as "anchors": @p value, -1 for none.
ts::WorkingSetAuxiliary anchorsOf(const std::function<int64_t(int64_t x, int64_t y)>& value, int64_t width,
                                  int64_t height) {
    ts::WorkingSetAuxiliary anchors;
    anchors.name = "anchors";
    anchors.type = DataType::Int64;
    anchors.bytes.resize(static_cast<size_t>(width * height) * sizeof(int64_t));
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const int64_t v = value(x, y);
            std::memcpy(&anchors.bytes[static_cast<size_t>(y * width + x) * sizeof(int64_t)], &v, sizeof(int64_t));
        }
    }
    return anchors;
}

// A spacing of 2 keeps the halo small beside the tile, so what scales with
// the tile weighs most against the declaration.
OperationPtr watershed(WatershedMarkers markers,
                       const MeasurementSelection& measurements = MeasurementSelection::standard()) {
    return makeWatershed(WatershedParameters()
                             .markers(markers)
                             .auxiliaryName("anchors")
                             .minimumMarkerDistancePx(1)
                             .maximumMarkerSpacingPx(2)
                             .measurements(measurements));
}

} // namespace

// The shared pattern's ramps run further than any spacing from their maxima,
// so the operation refuses it; instead, every type, and four planes of mixed
// types, hold cones of height 5 around peaks 8 pixels apart, at the default
// parameters.
TEST(WorkingSetSegment, WatershedBoundedOnCones) {
    const auto cone = [](int64_t x, int64_t y) {
        const int64_t d = std::max(std::abs((x + 4) % 8 - 4), std::abs((y + 4) % 8 - 4));
        return int64_t{5} - d;
    };
    const std::vector<std::vector<DataType>> typeSets = {
        {DataType::Float32, DataType::Float64, DataType::Byte, DataType::UInt16}, {DataType::Byte},
        {DataType::Int8}, {DataType::UInt16}, {DataType::Int16}, {DataType::UInt32}, {DataType::Int32},
        {DataType::Float16}, {DataType::Float32}, {DataType::Float64}, {DataType::Int64}, {DataType::UInt64}};
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const std::vector<DataType>& types : typeSets) {
            const OperationPtr op = makeWatershed(WatershedParameters());
            const int64_t side = tile + op->halo().left + op->halo().right;
            std::vector<std::vector<uint8_t>> planes;
            for (const DataType type : types) {
                const int64_t size = dataTypeSizeBytes(type);
                std::vector<uint8_t> plane(static_cast<size_t>(side * side * size));
                for (int64_t y = 0; y < side; ++y) {
                    for (int64_t x = 0; x < side; ++x) {
                        bool overflowed = false;
                        detail::writeSample(&plane[static_cast<size_t>(y * side * size)], x, type,
                                            detail::Sample{detail::Sample::Kind::Signed, cone(x, y), 0, 0.0},
                                            RoundingMode::Nearest, OverflowMode::Saturate, overflowed);
                    }
                }
                planes.push_back(std::move(plane));
            }
            const int64_t peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply);
            EXPECT_LE(peak, ts::declaredWorkingSet(*op, tile, tile))
                << dataTypeName(types.front()) << " and " << types.size() - 1 << " more, tile " << tile
                << ": measured " << peak << ", declared " << ts::declaredWorkingSet(*op, tile, tile);
        }
    }
}

namespace {

// The body of WatershedBoundedOnAdversarialInputs, with @p measurements.
void expectWatershedBoundedOnAdversarialInputs(const MeasurementSelection& measurements) {
    struct Input {
        const char* name;
        WatershedMarkers markers;
        std::function<double(int64_t, int64_t)> value;
        std::function<int64_t(int64_t, int64_t)> anchor;
    };
    const auto none = [](int64_t, int64_t) { return int64_t{-1}; };
    std::vector<Input> inputs = {
        {"maxima on a two-pixel grid", WatershedMarkers::LocalMaxima,
         [](int64_t x, int64_t y) { return x % 2 == 0 && y % 2 == 0 ? 2.0 : 1.0; }, none},
        {"maxima on a two-pixel grid, holes between", WatershedMarkers::LocalMaxima,
         [](int64_t x, int64_t y) {
             return x % 2 == 1 && y % 2 == 1 ? 0.0 : (x % 2 == 0 && y % 2 == 0 ? 2.0 : 1.0);
         },
         none},
        // Falling away from each anchor, so each pixel floods from a near one.
        {"sparse anchors", WatershedMarkers::AuxiliaryRaster,
         [](int64_t x, int64_t y) {
             return 4.0 - static_cast<double>(std::min(x % 3, 3 - x % 3) + std::min(y % 3, 3 - y % 3));
         },
         [](int64_t x, int64_t y) { return x % 3 == 0 && y % 3 == 0 ? x + 1000 * y : int64_t{-1}; }},
    };
    for (const LabelRaster& raster : adversarialLabelRasters()) {
        // The raster's 0 is background in plane 0 too, so every foreground pixel
        // is a marker.
        inputs.push_back({raster.name, WatershedMarkers::AuxiliaryRaster,
                          [&raster](int64_t x, int64_t y) { return raster.value(x, y) == 0 ? 0.0 : 1.0; },
                          [&raster](int64_t x, int64_t y) {
                              const int32_t v = raster.value(x, y);
                              return v == 0 ? int64_t{-1} : int64_t{v};
                          }});
    }
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const Input& input : inputs) {
            const OperationPtr probe = watershed(input.markers, measurements);
            const int64_t haloSide = tile + probe->halo().left + probe->halo().right;
            const ts::WorkingSetAuxiliary anchors = anchorsOf(input.anchor, haloSide, haloSide);
            for (const bool interior : {false, true}) {
                const int64_t margin = interior ? probe->halo().left + 3 : 0;
                for (const int32_t intensityPlanes : {0, 1, 3}) {
                    const std::vector<DataType> types(1 + static_cast<size_t>(intensityPlanes), DataType::Float64);
                    const std::vector<std::vector<uint8_t>> planes =
                        valuePlanesOf(input.value, haloSide, haloSide, intensityPlanes, margin);
                    const OperationPtr op = watershed(input.markers, measurements);
                    int64_t peak = 0;
                    try {
                        peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply,
                                                           &anchors);
                    } catch (const std::exception& e) {
                        ADD_FAILURE() << input.name << ", tile " << tile << ": " << e.what();
                        continue;
                    }
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    EXPECT_LE(peak, declared) << input.name << (interior ? ", kept inside" : "") << ", tile "
                                              << tile << ", " << intensityPlanes << " measured planes, "
                                              << measurements.count() << " kinds: measured "
                                              << peak << ", declared " << declared;
                }
            }
        }
    }
}

} // namespace

// The declaration covers the worst inputs with up to three measured planes,
// each basin emitted as seam fragments (the input reaches the tile's edge) or
// as finished objects (kept inside): with LocalMaxima markers, a maximum at
// every other pixel of every other row, so that many basins of four pixels
// flood; with AuxiliaryRaster markers, the label rasters of segment.contours
// as anchors, every pixel its own basin at worst, and sparse anchors, so that
// most pixels wait in the queue.
TEST(WorkingSetSegment, WatershedBoundedOnAdversarialInputs) {
    expectWatershedBoundedOnAdversarialInputs(MeasurementSelection::standard());
}

// PlaneMean adds a partial per basin and input plane, up to four, beside the
// measured planes' own: the same inputs with "Area,PlaneMean".
TEST(WorkingSetSegment, WatershedPlaneMeanBoundedOnAdversarialInputs) {
    expectWatershedBoundedOnAdversarialInputs(areaAndPlaneMean());
}

TEST(WorkingSetSegment, WatershedIntegratedBoundedOnAdversarialInputs) {
    expectWatershedBoundedOnAdversarialInputs(allKinds());
}

TEST(WorkingSetSegment, CatalogMirrorsWatershed) {
    const OperationPtr op = makeWatershed(WatershedParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.watershed"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.watershed"), op->workingSetBytesPerTile());
    // The catalog's figure is the default selection's, which has no PlaneMean;
    // an instance that selects it declares more.
    const OperationPtr planeMean = makeWatershed(WatershedParameters().measurements(areaAndPlaneMean()));
    EXPECT_GT(planeMean->workingSetBytesPerLevelPixel(), catalog.workingSetBytesPerLevelPixel("segment.watershed"));
}

// One small object finished whole, with three measured planes and every
// measurement in micrometres too: what does not scale with the tile is within
// the per-call figure alone.
TEST(WorkingSetSegment, WatershedPerCallCoversOneSmallObject) {
    const OperationPtr op =
        makeWatershed(WatershedParameters().minimumMarkerDistancePx(1).maximumMarkerSpacingPx(1));
    const std::vector<DataType> types{DataType::Float64, DataType::Float64, DataType::Float64, DataType::Float64};
    // The halo'd tile is 12 x 12 pixels: a 2 x 2 square inside the 6 x 6 tile.
    const std::vector<std::vector<uint8_t>> planes = valuePlanesOf(
        [](int64_t x, int64_t y) { return x >= 5 && x < 7 && y >= 5 && y < 7 ? 1.0 : 0.0; }, 12, 12, 3, 0);
    const int64_t peak = ts::measureWorkingSetPeakOn(*op, types, planes, 6, 6, ts::WorkingSetCall::Apply);
    EXPECT_LE(peak, op->workingSetBytesPerTile()) << "measured " << peak;
}

namespace {

// Three Byte planes, pink where @p mask is foreground and white elsewhere; with
// @p margin, white within that many pixels of the edge.
std::vector<std::vector<uint8_t>> rgbPlanesOf(const Mask& mask, int64_t width, int64_t height, int64_t margin) {
    static const uint8_t pink[3] = {225, 150, 195};
    std::vector<std::vector<uint8_t>> planes(3, std::vector<uint8_t>(static_cast<size_t>(width * height)));
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const bool inside = x >= margin && y >= margin && x < width - margin && y < height - margin;
            const bool tissue = inside && mask.foreground(x, y);
            for (size_t p = 0; p < 3; ++p) {
                planes[p][static_cast<size_t>(y * width + x)] = tissue ? pink[p] : 245;
            }
        }
    }
    return planes;
}

OperationPtr tissueDetect(int32_t radius) {
    return makeTissueDetect(TissueDetectParameters().closingRadiusPx(radius));
}

} // namespace

TEST(WorkingSetSegment, TissueDetectBoundedOnThePattern) {
    for (const int32_t radius : {0, 2}) {
        const auto make = [radius] { return tissueDetect(radius); };
        expectApplyBounded("segment.tissue_detect", make, {DataType::Byte, DataType::Byte, DataType::Byte});
        expectApplyBounded("segment.tissue_detect", make, {DataType::UInt16, DataType::UInt16, DataType::UInt16});
    }
}

// The declaration covers the worst masks, each region emitted as a seam
// fragment (the masks reach the tile's edge) or as a finished object (the
// masks kept inside): without a closing the masks are traced as they are; a
// closing of radius 1 or 2 fills their gaps and holes first.
TEST(WorkingSetSegment, TissueDetectBoundedOnAdversarialMasks) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const int32_t radius : {0, 1, 2}) {
            const int64_t halo = 2 * radius + 1;
            const int64_t haloSide = tile + 2 * halo;
            for (const Mask& mask : adversarialMasks()) {
                for (const bool interior : {false, true}) {
                    const std::vector<std::vector<uint8_t>> planes =
                        rgbPlanesOf(mask, haloSide, haloSide, interior ? halo + 3 : 0);
                    const OperationPtr op = tissueDetect(radius);
                    const int64_t peak =
                        ts::measureWorkingSetPeakOn(*op, {DataType::Byte, DataType::Byte, DataType::Byte}, planes,
                                                    tile, tile, ts::WorkingSetCall::Apply);
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    EXPECT_LE(peak, declared) << mask.name << (interior ? ", kept inside" : "") << ", tile " << tile
                                              << ", radius " << radius << ": measured " << peak << ", declared "
                                              << declared;
                }
            }
        }
    }
}

TEST(WorkingSetSegment, CatalogMirrorsTissueDetect) {
    const OperationPtr op = makeTissueDetect(TissueDetectParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.tissue_detect"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.tissue_detect"), op->workingSetBytesPerTile());
}

// One small object finished whole, its measurements in micrometres too: what
// does not scale with the tile is within the per-call figure alone.
TEST(WorkingSetSegment, TissueDetectPerCallCoversOneSmallObject) {
    const Mask square{"square", [](int64_t x, int64_t y) { return x >= 3 && x < 5 && y >= 3 && y < 5; }};
    const OperationPtr op = tissueDetect(0);
    const int64_t peak =
        ts::measureWorkingSetPeakOn(*op, {DataType::Byte, DataType::Byte, DataType::Byte},
                                    rgbPlanesOf(square, 8, 8, 0), 6, 6, ts::WorkingSetCall::Apply);
    EXPECT_LE(peak, op->workingSetBytesPerTile()) << "measured " << peak;
}

// Fluorescence mode takes the maximum over any number of planes before the
// same closing and segmentation; Triangle adds one whole-slide histogram.
TEST(WorkingSetSegment, TissueDetectFluorescenceBounded) {
    const auto fixed = [] {
        return makeTissueDetect(TissueDetectParameters()
                                    .mode(TissueMode::Fluorescence)
                                    .thresholdMethod(TissueThresholdMethod::Fixed)
                                    .intensityThreshold(100.0));
    };
    for (const size_t planes : {size_t{1}, size_t{3}, size_t{5}}) {
        expectApplyBounded("segment.tissue_detect fluorescence", fixed, std::vector<DataType>(planes, DataType::Byte));
    }
    expectApplyBounded("segment.tissue_detect fluorescence", fixed,
                       {DataType::UInt16, DataType::UInt16, DataType::UInt16});

    // The brightfield per-call figure plus the histogram and its local copy.
    constexpr int64_t kBrightfieldBytesPerTile = 4096;
    const auto triangle = [] { return makeTissueDetect(TissueDetectParameters().mode(TissueMode::Fluorescence)); };
    EXPECT_GE(triangle()->workingSetBytesPerTile(), kBrightfieldBytesPerTile + 2 * 65536 * 8);
    EXPECT_EQ(fixed()->workingSetBytesPerTile(), kBrightfieldBytesPerTile);
    EXPECT_GE(triangle()->accumulatedStateBytes(3), 65536 * 8);
    ts::expectGlobalBounded("segment.tissue_detect triangle", triangle, {DataType::Byte, DataType::Byte});
    ts::expectGlobalBounded("segment.tissue_detect triangle", triangle,
                            {DataType::UInt16, DataType::UInt16, DataType::UInt16});
}

// What a Triangle instance holds between calls, after accumulate() on its
// tiles and after combine() with the others, is within its declaration.
TEST(WorkingSetSegment, TissueDetectTriangleStateBoundsTheMeasuredState) {
    constexpr int64_t kSide = 64;
    for (const DataType type : {DataType::Byte, DataType::UInt16}) {
        const int64_t size = dataTypeSizeBytes(type);
        std::vector<uint8_t> bytes(static_cast<size_t>(kSide * kSide * size));
        for (size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<uint8_t>(i * 37 % 251);
        }
        std::vector<BlockPlane> planes;
        for (int32_t p = 0; p < 3; ++p) {
            planes.push_back(BlockPlane{bytes.data(), type, kSide * size, p});
        }
        const auto make = [] { return makeTissueDetect(TissueDetectParameters().mode(TissueMode::Fluorescence)); };
        ts::AllocationMeter meter;
        const OperationPtr run = make();
        const int64_t declared = run->accumulatedStateBytes(3);
        for (int32_t tile = 0; tile < 3; ++tile) {
            const int64_t before = meter.liveBytes();
            const OperationPtr tileInstance = make();
            const BlockView input(kSide, kSide, Rect64{0, 0, kSide, kSide}, 0, planes.data(), 3);
            detail::OperationContextState state;
            state.input = &input;
            state.output = nullptr;
            state.level = 0;
            state.tileRectAtLevel = state.tileRect = Rect64{0, 0, kSide, kSide};
            state.haloRectAtLevel = state.haloRect = Rect64{0, 0, kSide, kSide};
            state.levelScale = 1.0;
            state.tileIndex = 0;
            const auto context = detail::OperationContextAccess::make(std::move(state));
            tileInstance->accumulate(*context);
            EXPECT_LE(meter.liveBytes() - before, declared)
                << dataTypeName(type) << ": a tile instance, after accumulate()";
            run->combine(*tileInstance);
        }
        EXPECT_LE(meter.liveBytes(), declared) << dataTypeName(type) << ": the run instance, after combine()";
        run->finalizeAccumulation();
    }
}

namespace {

constexpr const char* kMultiresolution = "segment.multiresolution";

// Byte planes of a checkerboard of square cells of side @p cell, cut from the
// halo'd origin, so with an Interior placement each cell is one lattice seed's
// at seed scale @p cell (1 or 2): the gradient is the same everywhere, so each
// pixel joins the lattice point nearest along a path, the smaller key on a
// tie. Adjacent cells differ in every plane, so no pair fits; but the cell
// holding the centre takes its neighbours' colours, so there is at least one
// merge (the flipped cell and up to four neighbours may join) and the
// zero-merge rejection cannot fire. With @p uniform, every pixel is the dark
// colour instead.
std::vector<std::vector<uint8_t>> cellPlanesOf(int64_t side, int64_t cell, int32_t planes, bool uniform = false) {
    static const uint8_t dark[4] = {40, 90, 140, 190};
    static const uint8_t light[4] = {200, 30, 220, 60};
    const int64_t centre = side / 2 / cell;
    std::vector<std::vector<uint8_t>> out(static_cast<size_t>(planes), std::vector<uint8_t>(static_cast<size_t>(side * side)));
    for (int64_t y = 0; y < side; ++y) {
        for (int64_t x = 0; x < side; ++x) {
            const int64_t cx = x / cell;
            const int64_t cy = y / cell;
            const bool flipped = cx == centre && cy == centre;
            const bool isDark = uniform || (((cx + cy) % 2 == 0) != flipped);
            for (int32_t p = 0; p < planes; ++p) {
                out[static_cast<size_t>(p)][static_cast<size_t>(y * side + x)] = isDark ? dark[p] : light[p];
            }
        }
    }
    return out;
}

// Every pixel of @p cell x @p cell cells keyed by its cell: the supplied
// partition of the same cells.
ts::WorkingSetAuxiliary cellAnchorsOf(int64_t side, int64_t cell) {
    return anchorsOf([cell](int64_t x, int64_t y) { return (y / cell) * 1000000 + x / cell; }, side, side);
}

// One tile of a grid of tile x tile tiles over a level of @p levelSide pixels
// a side, three Byte planes of texture over its halo'd rect (unclipped: the
// halo of an edge tile reaches beyond the level, as the input reads it), and
// the context accumulate() reads.
class GridTile {
public:
    GridTile(int64_t tile, int64_t halo, int64_t gx, int64_t gy, int64_t levelSide) {
        const Rect64 tileRect{gx * tile, gy * tile, tile, tile};
        const Rect64 haloRect{tileRect.x - halo, tileRect.y - halo, tile + 2 * halo, tile + 2 * halo};
        area_ = haloRect.width * haloRect.height;
        for (int32_t p = 0; p < 3; ++p) {
            std::vector<uint8_t>& bytes = bytes_[static_cast<size_t>(p)];
            bytes.resize(static_cast<size_t>(area_));
            for (int64_t y = 0; y < haloRect.height; ++y) {
                for (int64_t x = 0; x < haloRect.width; ++x) {
                    const int64_t lx = haloRect.x + x + 1000;
                    const int64_t ly = haloRect.y + y + 1000;
                    bytes[static_cast<size_t>(y * haloRect.width + x)] =
                        static_cast<uint8_t>((lx * 37 + ly * 101 + p * 53) % 251);
                }
            }
            planes_[static_cast<size_t>(p)] = BlockPlane{bytes.data(), DataType::Byte, haloRect.width, p};
        }
        input_ = std::make_unique<BlockView>(haloRect.width, haloRect.height, haloRect, 0, planes_.data(), 3);
        detail::OperationContextState state;
        state.input = input_.get();
        state.output = nullptr;
        state.level = 0;
        state.tileRectAtLevel = state.tileRect = tileRect;
        state.haloRectAtLevel = state.haloRect = haloRect;
        state.levelRectAtLevel = Rect64{0, 0, levelSide, levelSide};
        state.levelScale = 1.0;
        state.tileIndex = gy * (levelSide / tile) + gx;
        context_ = detail::OperationContextAccess::make(std::move(state));
    }
    GridTile(const GridTile&) = delete;
    GridTile& operator=(const GridTile&) = delete;

    const OperationContext& context() const { return *context_; }
    int64_t haloedArea() const { return area_; }

private:
    std::array<std::vector<uint8_t>, 3> bytes_;
    std::array<BlockPlane, 3> planes_{};
    std::unique_ptr<BlockView> input_;
    std::unique_ptr<OperationContext> context_;
    int64_t area_ = 0;
};

OperationPtr latticeMultiresolution(int32_t seedScale, int32_t spacing) {
    return makeMultiresolutionSegmentation(
        MultiresolutionParameters().seedScalePx(seedScale).maximumMarkerSpacingPx(spacing));
}

} // namespace

// accumulate() on a fresh instance and apply() once finalised, on the shared
// pattern in every supported type, an interior tile (the operation reads the
// level's rect and seeds a lattice at non-negative level coordinates).
TEST(WorkingSetSegment, MultiresolutionBoundedOnTheMosaic) {
    const auto make = [] { return latticeMultiresolution(8, 8); };
    for (const DataType type : {DataType::Byte, DataType::Int8, DataType::UInt16, DataType::Int16}) {
        ts::expectGlobalBounded(kMultiresolution, make, {type, type, type}, ts::WorkingSetPlacement::Interior);
    }
}

// The measurements cost per plane and every band is measured, so four planes,
// the operation's most, at seed scales 2 and 8 on the shared pattern.
TEST(WorkingSetSegment, MultiresolutionBoundedOnFourPlanes) {
    for (const int32_t s : {2, 8}) {
        const auto make = [s] { return latticeMultiresolution(s, 8); };
        for (const DataType type : {DataType::Byte, DataType::UInt16}) {
            ts::expectGlobalBounded(kMultiresolution, make, {type, type, type, type},
                                    ts::WorkingSetPlacement::Interior);
        }
    }
}

namespace {

// The body of MultiresolutionBoundedOnAdversarialInputs, with @p measurements.
void expectMultiresolutionBoundedOnAdversarialInputs(const MeasurementSelection& measurements) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const int32_t cell : {1, 2}) {
            for (const bool supplied : {false, true}) {
                MultiresolutionParameters parameters;
                parameters.seedScalePx(cell).maximumMarkerSpacingPx(2).scale(1e-3).compactnessWeight(0.0).measurements(
                    measurements);
                if (supplied) {
                    parameters.partitionSource(PartitionSource::AuxiliaryRaster).auxiliaryName("anchors");
                }
                const OperationPtr probe = makeMultiresolutionSegmentation(parameters);
                const int64_t side = tile + probe->halo().left + probe->halo().right;
                const ts::WorkingSetAuxiliary anchors = cellAnchorsOf(side, cell);
                for (const int32_t planeCount : {1, 3, 4}) {
                    const std::vector<DataType> types(static_cast<size_t>(planeCount), DataType::Byte);
                    const std::vector<std::vector<uint8_t>> planes = cellPlanesOf(side, cell, planeCount);
                    const OperationPtr op = makeMultiresolutionSegmentation(parameters);
                    const std::string label = std::string(supplied ? "supplied" : "lattice") + " cells of " +
                                              std::to_string(cell) + ", tile " + std::to_string(tile) + ", " +
                                              std::to_string(planeCount) + " planes, " +
                                              std::to_string(measurements.count()) + " kinds";
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    // accumulate() also builds the tile instance's region graph,
                    // which the run plan reserves as that instance's state.
                    const int64_t tileInstance =
                        op->accumulatedStateBytes(planeCount) + op->accumulatedStateBytesOver(side * side, planeCount);
                    int64_t accumulatePeak = 0;
                    int64_t applyPeak = 0;
                    try {
                        accumulatePeak =
                            ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Accumulate,
                                                        &anchors, ts::WorkingSetPlacement::Interior);
                        op->finalizeAccumulation();
                        applyPeak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile,
                                                                ts::WorkingSetCall::Apply, &anchors,
                                                                ts::WorkingSetPlacement::Interior);
                    } catch (const std::exception& e) {
                        ADD_FAILURE() << label << ": " << e.what();
                        continue;
                    }
                    EXPECT_LE(accumulatePeak, declared + tileInstance)
                        << label << ", accumulate: measured " << accumulatePeak << ", declared " << declared
                        << " and a tile instance's state " << tileInstance;
                    EXPECT_LE(applyPeak, declared)
                        << label << ", apply: measured " << applyPeak << ", declared " << declared;
                }
            }
        }
    }
}

} // namespace

// apply() after a finalisation that merged next to nothing, so that nearly
// every seed is its own region: the most regions, rings and fragments. The
// lattice at seed scales 1 and 2 (the most seeds per pixel, and every pixel
// its own seed at 1) and the same cells supplied as a partition, with one,
// three and four planes. accumulate() is checked too, against the working
// set and the tile instance's state together.
TEST(WorkingSetSegment, MultiresolutionBoundedOnAdversarialInputs) {
    expectMultiresolutionBoundedOnAdversarialInputs(MeasurementSelection::standard());
}

// PlaneMean adds a partial per region and input plane, up to four, beside the
// bands' own: the same inputs with "Area,PlaneMean".
TEST(WorkingSetSegment, MultiresolutionPlaneMeanBoundedOnAdversarialInputs) {
    expectMultiresolutionBoundedOnAdversarialInputs(areaAndPlaneMean());
}

TEST(WorkingSetSegment, MultiresolutionIntegratedBoundedOnAdversarialInputs) {
    expectMultiresolutionBoundedOnAdversarialInputs(allKinds());
}

// What an instance holds between calls, measured by the meter: a tile
// instance after accumulate(), within the per-instance figure plus the figure
// over the tile's halo'd area; a run instance after combine() with the
// instances of two horizontally adjacent tiles, within the per-instance figure
// plus the figure over both halo'd areas; and the region graph a run instance holds after
// combining the 16 tile instances of a 4 x 4 grid, within the figure over the
// 16 halo'd areas, which the pipeline declares for the run instance.
TEST(WorkingSetSegment, MultiresolutionStateBoundsTheGraph) {
    const int64_t tile = ts::kWorkingSetTileSizes[1];
    const int64_t levelSide = 4 * tile;
    for (const int32_t s : {2, 8, 32}) {
        const auto make = [s] { return latticeMultiresolution(s, s); };
        const int64_t halo = 2 * s + 2;
        const OperationPtr probe = make();
        const int64_t fixed = probe->accumulatedStateBytes(3);

        // An interior tile of the grid.
        const GridTile inner(tile, halo, 1, 1, levelSide);
        const int64_t area = inner.haloedArea();
        const int64_t declared = fixed + probe->accumulatedStateBytesOver(area, 3);
        {
            ts::AllocationMeter meter;
            const OperationPtr op = make();
            op->accumulate(inner.context());
            const int64_t retained = meter.liveBytes();
            EXPECT_LE(retained, declared) << "seed scale " << s << ", a tile instance after accumulate(): retained "
                                          << retained << ", declared " << declared;
        }
        {
            // The tile to the right: two distinct tiles sharing halo columns.
            const GridTile right(tile, halo, 2, 1, levelSide);
            const int64_t pairDeclared = fixed + probe->accumulatedStateBytesOver(2 * area, 3);
            const OperationPtr a = make();
            const OperationPtr b = make();
            a->accumulate(inner.context());
            b->accumulate(right.context());
            ts::AllocationMeter meter;
            const OperationPtr run = make();
            run->combine(*a);
            run->combine(*b);
            const int64_t retained = meter.liveBytes();
            EXPECT_LE(retained, pairDeclared) << "seed scale " << s
                                              << ", a run instance after combine() of two adjacent tiles: retained "
                                              << retained << ", declared " << pairDeclared;
        }
        {
            ts::AllocationMeter meter;
            const OperationPtr run = make();
            const int64_t empty = meter.liveBytes();
            for (int64_t gy = 0; gy < 4; ++gy) {
                for (int64_t gx = 0; gx < 4; ++gx) {
                    const GridTile grid(tile, halo, gx, gy, levelSide);
                    const OperationPtr tileInstance = make();
                    tileInstance->accumulate(grid.context());
                    run->combine(*tileInstance);
                }
            }
            const int64_t graph = meter.liveBytes() - empty;
            const int64_t over = probe->accumulatedStateBytesOver(16 * area, 3);
            EXPECT_LE(graph, over) << "seed scale " << s << ", the graph of 16 combined tiles: held " << graph
                                   << ", declared " << over;
            EXPECT_LE(empty, fixed) << "seed scale " << s << ", an empty instance: held " << empty << ", declared "
                                    << fixed;
        }
    }
}

TEST(WorkingSetSegment, CatalogMirrorsMultiresolution) {
    const OperationPtr op = makeMultiresolutionSegmentation(MultiresolutionParameters());
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel(kMultiresolution), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile(kMultiresolution), op->workingSetBytesPerTile());
    EXPECT_EQ(catalog.accumulatedStateBytes(kMultiresolution, 3), op->accumulatedStateBytes(3));
    EXPECT_EQ(catalog.accumulatedStateBytesOver(kMultiresolution, int64_t{1} << 20, 3),
              op->accumulatedStateBytesOver(int64_t{1} << 20, 3));
    // The catalog's figure is the default selection's, which has no PlaneMean;
    // an instance that selects it declares more.
    const OperationPtr planeMean =
        makeMultiresolutionSegmentation(MultiresolutionParameters().measurements(areaAndPlaneMean()));
    EXPECT_GT(planeMean->workingSetBytesPerLevelPixel(), catalog.workingSetBytesPerLevelPixel(kMultiresolution));
}

// What does not scale with the tile: on a 6 x 6 tile (18 x 18 halo'd at a
// spacing of 2, 8 x 8 supplied), four planes, one object of uniform colour or
// many small cells, the lattice or the same cells supplied, each call's whole
// peak, the graph accumulate() builds included, is within the per-call figure
// alone, so its residual over the per-pixel figure is too.
TEST(WorkingSetSegment, MultiresolutionPerCallCoversASmallTile) {
    constexpr int64_t kTile = 6;
    for (const bool supplied : {false, true}) {
        for (const bool uniform : {true, false}) {
            MultiresolutionParameters parameters;
            parameters.seedScalePx(2).maximumMarkerSpacingPx(2).scale(1e-3).compactnessWeight(0.0);
            if (supplied) {
                parameters.partitionSource(PartitionSource::AuxiliaryRaster).auxiliaryName("anchors");
            }
            const OperationPtr op = makeMultiresolutionSegmentation(parameters);
            const int64_t side = kTile + op->halo().left + op->halo().right;
            const int64_t area = side * side;
            const ts::WorkingSetAuxiliary anchors = cellAnchorsOf(side, 2);
            const std::vector<DataType> types(4, DataType::Byte);
            const std::vector<std::vector<uint8_t>> planes = cellPlanesOf(side, 2, 4, uniform);
            const std::string label =
                std::string(supplied ? "supplied" : "lattice") + (uniform ? ", one colour" : ", cells");
            const int64_t accumulatePeak =
                ts::measureWorkingSetPeakOn(*op, types, planes, kTile, kTile, ts::WorkingSetCall::Accumulate,
                                            &anchors, ts::WorkingSetPlacement::Interior);
            op->finalizeAccumulation();
            const int64_t applyPeak =
                ts::measureWorkingSetPeakOn(*op, types, planes, kTile, kTile, ts::WorkingSetCall::Apply, &anchors,
                                            ts::WorkingSetPlacement::Interior);
            EXPECT_LE(accumulatePeak, op->workingSetBytesPerTile())
                << label << ", accumulate: measured " << accumulatePeak << " on " << area << " halo'd pixels";
            EXPECT_LE(applyPeak, op->workingSetBytesPerTile())
                << label << ", apply: measured " << applyPeak << " on " << area << " halo'd pixels";
        }
    }
}

namespace {

int64_t packedPixel(int64_t x, int64_t y) { return (y << 31) | x; }

// What a refine_objects meter input's one action does with every raw object.
enum class Refinement {
    None,      // no action: every object leaves unchanged
    Remove,    // an empty chain: every object is removed
    Threshold, // the pixels above 0.5, one piece per 4-connected part
    Split,     // the clump split: a distance transform of the mask, flooded
    Merge,     // no chain, merging within 4 pixels
    MergeSplit // merging within 4 pixels, then the clump split
};

// segment.refine_objects with the raw objects and the one selection both bound
// as "anchors", so that every raw object is selected.
OperationPtr refineObjects(Refinement refinement, int32_t maximumObjectSizePx,
                           const MeasurementSelection& measurements) {
    RefineObjectsParameters parameters = RefineObjectsParameters()
                                             .auxiliaryName("anchors")
                                             .maximumObjectSizePx(maximumObjectSizePx)
                                             .measurements(measurements);
    RefineAction action = RefineAction().select("anchors");
    if (refinement == Refinement::Threshold) {
        action.addOperation("pixel.threshold_fixed", OperationParameters().setDouble("value", 0.5))
            .addOperation("segment.connected_components", OperationParameters());
    } else if (refinement == Refinement::Split || refinement == Refinement::MergeSplit) {
        action.addOperation("pixel.distance_transform", OperationParameters().setInt("maximumDistancePx", 16))
            .addOperation("segment.watershed", OperationParameters().setInt("minimumMarkerDistancePx", 3))
            .minimumPieceAreaPx(30)
            .maximumNeckRatio(0.85);
    }
    if (refinement == Refinement::Merge || refinement == Refinement::MergeSplit) {
        action.mergeDistancePx(4);
    }
    if (refinement != Refinement::None) {
        parameters.addAction(action);
    }
    return makeRefineObjects(parameters);
}

// One meter input of segment.refine_objects, by halo'd pixel coordinates (the
// tile lies inside its level, so these are level coordinates too).
struct RefineInput {
    const char* name;
    Refinement refinement;
    int32_t maximumObjectSizePx;
    std::function<double(int64_t x, int64_t y)> value;
    std::function<int64_t(int64_t x, int64_t y)> anchor;
};

// The two-disc clump of test_refine_objects.cpp on a grid, every 60 columns
// and 40 rows: discs of radius 12, centres 18 apart, the samples falling from
// 200 at each centre; each clump anchored at the top of its left disc.
double clumpValue(int64_t x, int64_t y, int64_t* anchor) {
    *anchor = -1;
    if (x < 8 || y < 8) {
        return 0.0;
    }
    const int64_t cx = 20 + 60 * ((x - 8) / 60);
    const int64_t cy = 20 + 40 * ((y - 8) / 40);
    const int64_t d0 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
    const int64_t d1 = (x - cx - 18) * (x - cx - 18) + (y - cy) * (y - cy);
    if (std::min(d0, d1) > 144) {
        return 0.0;
    }
    *anchor = packedPixel(cx, cy - 12);
    return 200.0 - static_cast<double>(std::min(d0, d1));
}

// The body of the refine_objects meter tests: each input at every tile size,
// with one and three measured planes, every apply() within the declaration.
void expectRefineObjectsBounded(const std::vector<RefineInput>& inputs, const MeasurementSelection& measurements) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const RefineInput& input : inputs) {
            const OperationPtr probe = refineObjects(input.refinement, input.maximumObjectSizePx, measurements);
            const int64_t haloSide = tile + probe->halo().left + probe->halo().right;
            const ts::WorkingSetAuxiliary anchors = anchorsOf(input.anchor, haloSide, haloSide);
            for (const int32_t intensityPlanes : {0, 2}) {
                const std::vector<DataType> types(1 + static_cast<size_t>(intensityPlanes), DataType::Float64);
                const std::vector<std::vector<uint8_t>> planes =
                    valuePlanesOf(input.value, haloSide, haloSide, intensityPlanes, 0);
                const OperationPtr op = refineObjects(input.refinement, input.maximumObjectSizePx, measurements);
                int64_t peak = 0;
                try {
                    peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply,
                                                       &anchors, ts::WorkingSetPlacement::Interior);
                } catch (const std::exception& e) {
                    ADD_FAILURE() << input.name << ", tile " << tile << ": " << e.what();
                    continue;
                }
                const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                const double perPixel = static_cast<double>(peak) / static_cast<double>(haloSide * haloSide);
                EXPECT_LE(peak, declared) << input.name << ", tile " << tile << ", " << intensityPlanes + 1
                                          << " planes, " << measurements.count() << " kinds: measured " << peak
                                          << " (" << perPixel << " per halo'd pixel), declared " << declared;
            }
        }
    }
}

// Inputs that maximise what refinement allocates beside its blocks: the most
// raw objects (every pixel its own) and the most emitted regions, objects
// with different anchors side by side, each replaced by itself, split, left
// unchanged or removed. A size of 3 keeps the halo small beside the tile, so
// what scales with the tile weighs most against the declaration.
std::vector<RefineInput> adversarialRefineInputs() {
    const auto one = [](int64_t, int64_t) { return 1.0; };
    const auto ownAnchor = [](int64_t x, int64_t y) { return packedPixel(x, y); };
    return {
        {"every pixel its own object, each replaced by itself", Refinement::Threshold, 3, one, ownAnchor},
        {"every pixel its own object, left unchanged", Refinement::None, 3, one, ownAnchor},
        {"every pixel its own object, removed", Refinement::Remove, 3, one, ownAnchor},
        // Each object three pixels across, its middle pixel dark: split into
        // two one-pixel pieces, each touching other objects' pieces on three sides.
        {"triples split in two", Refinement::Threshold, 3,
         [](int64_t x, int64_t) { return x % 3 == 1 ? 0.0 : 1.0; },
         [](int64_t x, int64_t y) { return packedPixel(x - x % 3, y); }},
        {"two-pixel objects, every other pixel kept", Refinement::Threshold, 3,
         [](int64_t x, int64_t y) { return (x + y) % 2 == 0 ? 1.0 : 0.0; },
         [](int64_t x, int64_t y) { return packedPixel(x - x % 2, y); }},
        {"checkerboard of one-pixel objects", Refinement::Threshold, 3, one,
         [](int64_t x, int64_t y) { return (x + y) % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
    };
}

std::vector<RefineInput> clumpInputs() {
    return {{"two-disc clumps split", Refinement::Split, 64,
             [](int64_t x, int64_t y) {
                 int64_t anchor = -1;
                 return clumpValue(x, y, &anchor);
             },
             [](int64_t x, int64_t y) {
                 int64_t anchor = -1;
                 clumpValue(x, y, &anchor);
                 return anchor;
             }}};
}

// The anchor of the disc of radius 8 holding pixel (x, y), its first pixel, or
// -1: pairs of discs at gap 3, every 60 columns and 24 rows.
int64_t pairAnchor(int64_t x, int64_t y) {
    if (x < 0 || y < 0) {
        return -1;
    }
    const int64_t cy = 10 + 24 * (y / 24);
    for (const int64_t cx : {10 + 60 * (x / 60), 30 + 60 * (x / 60)}) {
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 64) {
            return packedPixel(cx, cy - 8);
        }
    }
    return -1;
}

std::vector<RefineInput> pairInputs(Refinement refinement) {
    return {{"disc pairs at gap 3", refinement, 64,
             [](int64_t x, int64_t y) { return pairAnchor(x, y) < 0 ? 0.0 : 1.0; }, pairAnchor}};
}

// Merging at its most raw objects: one-pixel objects in blocks of 16 x 16
// pixels, 5 apart, each a group of 256 that fits the size.
RefineInput touchingBlocksInput(Refinement refinement) {
    return {"blocks of one-pixel objects", refinement, 16, [](int64_t, int64_t) { return 1.0; },
            [](int64_t x, int64_t y) { return x % 21 < 16 && y % 21 < 16 ? packedPixel(x, y) : int64_t{-1}; }};
}

// The same at gap 1, a bridge between every two neighbours.
RefineInput spacedBlocksInput(Refinement refinement) {
    return {"blocks of one-pixel objects at gap 1", refinement, 16, [](int64_t, int64_t) { return 1.0; },
            [](int64_t x, int64_t y) {
                const bool object = x % 20 < 15 && y % 20 < 15 && x % 20 % 2 == 0 && y % 20 % 2 == 0;
                return object ? packedPixel(x, y) : int64_t{-1};
            }};
}

// Every pixel its own object in one group no tile holds whole, for merging
// alone: the group is oversize and never reaches a chain.
RefineInput oneGroupInput() {
    return {"every pixel its own object, one group", Refinement::Merge, 4, [](int64_t, int64_t) { return 1.0; },
            packedPixel};
}

} // namespace

// The clumps of the tiling tests, split by a distance-transform watershed
// chain with the absorption and the neck test: one block at a time, within
// the per-tile figure, beside the per-pixel arrays.
TEST(WorkingSetSegment, RefineObjectsBoundedOnClumps) {
    expectRefineObjectsBounded(clumpInputs(), MeasurementSelection::standard());
}

TEST(WorkingSetSegment, RefineObjectsBoundedOnAdversarialInputs) {
    expectRefineObjectsBounded(adversarialRefineInputs(), MeasurementSelection::standard());
}

// PlaneMean adds a partial per emitted region and input plane, up to four,
// every tile pixel its own region at worst: the same inputs with "Area,PlaneMean".
TEST(WorkingSetSegment, RefineObjectsPlaneMeanBoundedOnAdversarialInputs) {
    expectRefineObjectsBounded(adversarialRefineInputs(), areaAndPlaneMean());
}

TEST(WorkingSetSegment, RefineObjectsIntegratedBoundedOnAdversarialInputs) {
    expectRefineObjectsBounded(adversarialRefineInputs(), allKinds());
}

// Merging within 4 pixels: the object tables and the bridges of many pairs, one
// bridge at a time within the per-tile figure.
TEST(WorkingSetSegment, RefineObjectsMergeBoundedOnPairs) {
    expectRefineObjectsBounded(pairInputs(Refinement::Merge), MeasurementSelection::standard());
}

// Merging alone on the inputs with the most raw objects, in groups too large to
// refine and in groups that fit.
TEST(WorkingSetSegment, RefineObjectsMergeBoundedOnAdversarialInputs) {
    expectRefineObjectsBounded(
        {touchingBlocksInput(Refinement::Merge), spacedBlocksInput(Refinement::Merge), oneGroupInput()},
        MeasurementSelection::standard());
}

// Merging, then splitting the mask: the pairs, and the inputs with the most raw
// objects in groups that fit, one test each to stay well within the timeout.
TEST(WorkingSetSegment, RefineObjectsMergeSplitBoundedOnPairs) {
    expectRefineObjectsBounded(pairInputs(Refinement::MergeSplit), MeasurementSelection::standard());
}

TEST(WorkingSetSegment, RefineObjectsMergeSplitBoundedOnTouchingBlocks) {
    expectRefineObjectsBounded({touchingBlocksInput(Refinement::MergeSplit)}, MeasurementSelection::standard());
}

TEST(WorkingSetSegment, RefineObjectsMergeSplitBoundedOnSpacedBlocks) {
    expectRefineObjectsBounded({spacedBlocksInput(Refinement::MergeSplit)}, MeasurementSelection::standard());
}

TEST(WorkingSetSegment, CatalogMirrorsRefineObjects) {
    // The catalog declares for the defaults with a raw binding named.
    const OperationPtr op = makeRefineObjects(RefineObjectsParameters().auxiliaryName("raw"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.refine_objects"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.refine_objects"), op->workingSetBytesPerTile());
    // An instance that selects PlaneMean declares more per pixel; one with a
    // chain declares more per tile, its blocks.
    const OperationPtr planeMean =
        makeRefineObjects(RefineObjectsParameters().auxiliaryName("raw").measurements(areaAndPlaneMean()));
    EXPECT_GT(planeMean->workingSetBytesPerLevelPixel(),
              catalog.workingSetBytesPerLevelPixel("segment.refine_objects"));
    EXPECT_GT(refineObjects(Refinement::Split, 64, MeasurementSelection::standard())->workingSetBytesPerTile(),
              catalog.workingSetBytesPerTile("segment.refine_objects"));
}

namespace {

// segment.expand_cells with the nuclei bound as "anchors"; the weight is given
// with Propagation growth only, the membrane width when positive and the
// membrane threshold when not null.
OperationPtr expandCells(int32_t radiusPx, int32_t maximumNucleusSizePx, const MeasurementSelection& measurements,
                         CellGrowth growth = CellGrowth::Distance, double intensityWeight = 0.0,
                         int32_t membraneWidthPx = 0, const double* threshold = nullptr) {
    ExpandCellsParameters parameters = ExpandCellsParameters()
                                           .nuclei("anchors")
                                           .radiusPx(radiusPx)
                                           .maximumNucleusSizePx(maximumNucleusSizePx)
                                           .measurements(measurements);
    if (growth == CellGrowth::Propagation) {
        parameters.growth(growth).intensityWeight(intensityWeight);
    }
    if (membraneWidthPx > 0) {
        parameters.membraneWidthPx(membraneWidthPx);
    }
    if (threshold != nullptr) {
        parameters.membraneThreshold(*threshold);
    }
    return makeExpandCells(parameters);
}

// The membrane threshold of the meter inputs that have one, the middle of the
// values of plane 0 there.
constexpr double kThreshold = 8.0;

// One meter input of segment.expand_cells: its nuclei raster, by halo'd pixel
// coordinates (the tile lies inside its level, so these are level coordinates
// too).
struct ExpandInput {
    const char* name;
    int32_t radiusPx;
    int32_t maximumNucleusSizePx;
    std::function<int64_t(int64_t x, int64_t y)> anchor;
    CellGrowth growth = CellGrowth::Distance;
    double intensityWeight = 0.0;
    int32_t membraneWidthPx = 0;
    const double* threshold = nullptr;
};

// Inputs that maximise what expansion allocates beside its blocks: the most
// cells (every pixel a nucleus of its own, or one-pixel nuclei a pixel or two
// apart, so that the cells are tiny and touch), and long thin cells with the
// most vertices (diagonal nuclei, whose cells are staircases). Small sizes
// and radii keep the halo small beside the tile, so what scales with the tile
// weighs most against the declaration.
std::vector<ExpandInput> adversarialExpandInputs() {
    return {
        {"every pixel its own nucleus", 1, 1, [](int64_t x, int64_t y) { return packedPixel(x, y); }},
        {"one-pixel nuclei on a checkerboard", 1, 1,
         [](int64_t x, int64_t y) { return (x + y) % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
        {"one-pixel nuclei every other row and column", 1, 1,
         [](int64_t x, int64_t y) { return x % 2 == 0 && y % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
        {"one-pixel nuclei every third row and column", 2, 1,
         [](int64_t x, int64_t y) { return x % 3 == 0 && y % 3 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
        // Columns of 16 pixels in every other column: cells 2 x 16.
        {"thin columns", 1, 16,
         [](int64_t x, int64_t y) { return x % 2 == 0 ? packedPixel(x, y - y % 16) : int64_t{-1}; }},
        // Every third anti-diagonal, cut into 16-column pieces, each anchored
        // at its first pixel (its rightmost): cells that are staircases three
        // pixels thick.
        {"diagonal staircases", 1, 16,
         [](int64_t x, int64_t y) {
             if ((x + y) % 3 != 0) {
                 return int64_t{-1};
             }
             const int64_t first = std::min(x - x % 16 + 15, x + y);
             return packedPixel(first, x + y - first);
         }},
        // Few nuclei and a wide radius, so that the paths spread over nearly all the
        // halo rect, over the varying plane 0 every input is measured on.
        {"propagation-sparse", 24, 4,
         [](int64_t x, int64_t y) { return x % 16 == 0 && y % 16 == 0 ? packedPixel(x, y) : int64_t{-1}; },
         CellGrowth::Propagation, 0.25},
        // Many small cells, each with a membrane pass and its measurements.
        {"membrane on every-other-row nuclei", 2, 1,
         [](int64_t x, int64_t y) { return x % 2 == 0 && y % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; },
         CellGrowth::Distance, 0.0, 2, &kThreshold},
        {"membrane on propagation-sparse", 24, 4,
         [](int64_t x, int64_t y) { return x % 16 == 0 && y % 16 == 0 ? packedPixel(x, y) : int64_t{-1}; },
         CellGrowth::Propagation, 0.25, 4, &kThreshold},
        // The widest membrane, so the most disc offsets.
        {"membrane width 32 on sparse nuclei", 4, 1,
         [](int64_t x, int64_t y) { return x % 16 == 0 && y % 16 == 0 ? packedPixel(x, y) : int64_t{-1}; },
         CellGrowth::Distance, 0.0, 32, &kThreshold},
    };
}

// The body of the expand_cells meter tests: each input at every tile size,
// with one and three measured planes, every apply() within the declaration.
void expectExpandCellsBounded(const MeasurementSelection& measurements) {
    for (const int64_t tile : ts::kWorkingSetTileSizes) {
        for (const ExpandInput& input : adversarialExpandInputs()) {
            const OperationPtr probe = expandCells(input.radiusPx, input.maximumNucleusSizePx, measurements,
                                                   input.growth, input.intensityWeight, input.membraneWidthPx,
                                                   input.threshold);
            const int64_t haloSide = tile + probe->halo().left + probe->halo().right;
            const ts::WorkingSetAuxiliary anchors = anchorsOf(input.anchor, haloSide, haloSide);
            for (const int32_t intensityPlanes : {0, 2}) {
                const std::vector<DataType> types(1 + static_cast<size_t>(intensityPlanes), DataType::Float64);
                const std::vector<std::vector<uint8_t>> planes = valuePlanesOf(
                    [](int64_t x, int64_t y) { return static_cast<double>((x * 3 + y) % 17); }, haloSide, haloSide,
                    intensityPlanes, 0);
                const OperationPtr op = expandCells(input.radiusPx, input.maximumNucleusSizePx, measurements,
                                                    input.growth, input.intensityWeight, input.membraneWidthPx,
                                                    input.threshold);
                int64_t peak = 0;
                try {
                    peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply,
                                                       &anchors, ts::WorkingSetPlacement::Interior);
                } catch (const std::exception& e) {
                    ADD_FAILURE() << input.name << ", tile " << tile << ": " << e.what();
                    continue;
                }
                const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                const double perPixel = static_cast<double>(peak) / static_cast<double>(haloSide * haloSide);
                EXPECT_LE(peak, declared) << input.name << ", tile " << tile << ", " << intensityPlanes + 1
                                          << " planes, " << measurements.count() << " kinds: measured " << peak
                                          << " (" << perPixel << " per halo'd pixel), declared " << declared;
            }
        }
    }
}

} // namespace

TEST(WorkingSetSegment, ExpandCellsBoundedOnAdversarialInputs) {
    expectExpandCellsBounded(MeasurementSelection::standard());
}

// The cells' compartment means come from the operation's own sums, so
// "Area,PlaneMean" stays within the same declaration.
TEST(WorkingSetSegment, ExpandCellsPlaneMeanBoundedOnAdversarialInputs) {
    expectExpandCellsBounded(areaAndPlaneMean());
}

TEST(WorkingSetSegment, ExpandCellsIntegratedBoundedOnAdversarialInputs) {
    expectExpandCellsBounded(allKinds());
}

// The disc offsets a membrane width adds do not scale with the tile, so the
// per-tile figure holds them: a pair of int32 for each pixel but the centre
// within (width + 1/2) of it. Without a width the figure is as it was.
TEST(WorkingSetSegment, ExpandCellsDeclaresTheDiscOffsets) {
    const auto declared = [](int32_t membraneWidthPx) {
        return expandCells(4, 1, MeasurementSelection::standard(), CellGrowth::Distance, 0.0, membraneWidthPx)
            ->workingSetBytesPerTile();
    };
    EXPECT_EQ(declared(0), 16384);
    for (const int32_t width : {1, 8, 32}) {
        int64_t offsets = 0;
        for (int32_t dy = -width; dy <= width; ++dy) {
            for (int32_t dx = -width; dx <= width; ++dx) {
                offsets += (dx != 0 || dy != 0) && dx * dx + dy * dy <= width * width + width ? 1 : 0;
            }
        }
        EXPECT_GE(declared(width), declared(0) + offsets * 8) << "width " << width;
    }
}

TEST(WorkingSetSegment, CatalogMirrorsExpandCells) {
    // The catalog declares for the defaults with the nucleus binding and sizes named.
    const OperationPtr op =
        makeExpandCells(ExpandCellsParameters().nuclei("nuclei").radiusPx(1).maximumNucleusSizePx(1));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("segment.expand_cells"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("segment.expand_cells"), op->workingSetBytesPerTile());
}

// measure.intensity on the most objects a tile can own, every pixel one of its
// own, and on few; the planes are measured one after the other, so three take
// what one takes; a long prefix lengthens every name.
TEST(MeasureIntensity, WorkingSetIsDeclared) {
    const std::vector<std::pair<const char*, std::function<int64_t(int64_t, int64_t)>>> inputs = {
        {"every pixel its own object", [](int64_t x, int64_t y) { return packedPixel(x, y); }},
        {"one-pixel objects on a checkerboard",
         [](int64_t x, int64_t y) { return (x + y) % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
        {"no object", [](int64_t, int64_t) { return int64_t{-1}; }}};
    for (const std::string& prefix : {std::string(), std::string(1000, 'p')}) {
        for (const int64_t tile : {int64_t{1}, ts::kWorkingSetTileSizes[0], ts::kWorkingSetTileSizes[1]}) {
            for (const auto& input : inputs) {
                for (const int32_t extraPlanes : {0, 2}) {
                    const OperationPtr op = makeMeasureIntensity(MeasureIntensityParameters()
                                                                     .objects("anchors")
                                                                     .maximumObjectSizePx(1)
                                                                     .prefix(prefix.c_str())
                                                                     .measurements(MeasurementSelection()
                                                                                       .add(MeasurementKind::IntensityMean)
                                                                                       .add(MeasurementKind::PlaneMean)));
                    const int64_t side = tile + op->halo().left + op->halo().right;
                    ts::WorkingSetAuxiliary anchors = anchorsOf(input.second, side, side);
                    anchors.layer = LayerId(2);
                    const std::vector<DataType> types(1 + static_cast<size_t>(extraPlanes), DataType::Float64);
                    const std::vector<std::vector<uint8_t>> planes = valuePlanesOf(
                        [](int64_t x, int64_t y) { return static_cast<double>((x * 3 + y) % 17); }, side, side,
                        extraPlanes, 0);
                    const int64_t peak =
                        ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply,
                                                    &anchors, ts::WorkingSetPlacement::Interior);
                    const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                    EXPECT_LE(peak, declared) << input.first << ", tile " << tile << ", " << types.size()
                                              << " planes, prefix of " << prefix.size() << ": measured " << peak
                                              << " (" << static_cast<double>(peak) / static_cast<double>(side * side)
                                              << " per halo'd pixel)";
                    if (std::string(input.first) == "every pixel its own object" && tile > 1) {
                        // The meter saw the map: at least an anchor and its sums per owned object.
                        EXPECT_GE(peak, tile * tile * 48) << "tile " << tile;
                    }
                }
            }
        }
    }
    const OperationPtr op = makeMeasureIntensity(MeasureIntensityParameters().objects("objects"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("measure.intensity"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("measure.intensity"), op->workingSetBytesPerTile());
}

// measure.texture with every feature and the most names and matrices: on the
// most objects a tile can own, where the map weighs most, and on one object
// over the whole halo'd tile, where the buffers over its box do. The halo'd
// tile is the whole level, so an object that reaches its sides is not cut.
TEST(MeasureTexture, WorkingSetIsDeclared) {
    struct Input {
        const char* name;
        bool wholeTile; // one object of the tile's size; otherwise of one pixel
        std::function<int64_t(int64_t x, int64_t y, int64_t side)> anchor;
    };
    const std::vector<Input> inputs = {
        {"every pixel its own object", false, [](int64_t x, int64_t y, int64_t) { return packedPixel(x, y); }},
        {"one-pixel objects on a checkerboard", false,
         [](int64_t x, int64_t y, int64_t) { return (x + y) % 2 == 0 ? packedPixel(x, y) : int64_t{-1}; }},
        {"no object", false, [](int64_t, int64_t, int64_t) { return int64_t{-1}; }},
        // A full map and the buffers over the largest box at once.
        {"every pixel its own object but two opposite corners of one", false,
         [](int64_t x, int64_t y, int64_t side) {
             const bool corner = (x == 0 && y == 0) || (x == side - 1 && y == side - 1);
             return corner ? packedPixel(side / 2, side / 2) : packedPixel(x, y);
         }},
        {"one object over the halo'd tile", true,
         [](int64_t, int64_t, int64_t side) { return packedPixel(side / 2, side / 2); }}};
    for (const std::string& prefix : {std::string(), std::string(1000, 'p')}) {
        for (const int64_t tile : {int64_t{1}, ts::kWorkingSetTileSizes[0], ts::kWorkingSetTileSizes[1]}) {
            for (const Input& input : inputs) {
                if (&input == &inputs[3] && tile == ts::kWorkingSetTileSizes[1]) {
                    continue; // slow, and the peak is the map's alone, as of the first input
                }
                for (const int32_t levels : {8, 64}) {
                    const OperationPtr op =
                        makeMeasureTexture(MeasureTextureParameters()
                                               .objects("anchors")
                                               .levels(levels)
                                               .distancesPx("1,2,4,8,16,32,48,64")
                                               .windowPx(31)
                                               .maximumObjectSizePx(input.wholeTile ? static_cast<int32_t>(tile) : 1)
                                               .prefix(prefix.c_str()));
                    const int64_t side = tile + op->halo().left + op->halo().right;
                    ts::WorkingSetAuxiliary anchors = anchorsOf(
                        [&](int64_t x, int64_t y) { return input.anchor(x, y, side); }, side, side);
                    anchors.layer = LayerId(2);
                    for (const int32_t extraPlanes : {0, 2}) {
                        const std::vector<DataType> types(1 + static_cast<size_t>(extraPlanes), DataType::Float64);
                        const std::vector<std::vector<uint8_t>> planes = valuePlanesOf(
                            [](int64_t x, int64_t y) { return static_cast<double>((x * 3 + y) % 17); }, side, side,
                            extraPlanes, 0);
                        const int64_t peak =
                            ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile, ts::WorkingSetCall::Apply,
                                                        &anchors, ts::WorkingSetPlacement::Interior);
                        const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                        EXPECT_LE(peak, declared)
                            << input.name << ", tile " << tile << ", " << levels << " levels, " << types.size()
                            << " planes, prefix of " << prefix.size() << ": measured " << peak << " ("
                            << static_cast<double>(peak) / static_cast<double>(side * side) << " per halo'd pixel)";
                        if (input.wholeTile && tile > 1) {
                            // The meter saw the buffers: a level per pixel of the box and the four matrices.
                            EXPECT_GE(peak, side * side + int64_t{4} * levels * levels * 8)
                                << "tile " << tile << ", " << levels << " levels";
                        }
                    }
                }
            }
        }
    }
    const OperationPtr op = makeMeasureTexture(MeasureTextureParameters().objects("objects"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("measure.texture"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("measure.texture"), op->workingSetBytesPerTile());
}

// measure.spots on three Float32 planes with the counts of all of them kept for
// the ratios: with a wide halo, where the buffers over the walked rect weigh
// most, and with the narrowest, where the tile owns nearly an object per pixel.
TEST(WorkingSetSegment, MeasureSpotsIsDeclared) {
    struct Setting {
        const char* name;
        MeasureSpotsParameters parameters;
        const char* ratios;
        std::string prefix;
        int64_t margin; // of the response's rect around the tile: the size and one, and the distance
    };
    const MeasureSpotsParameters wide =
        MeasureSpotsParameters().maximumObjectSizePx(256).minimumDistancePx(16).sigmaMinPx(2.0).sigmaMaxPx(8.0).scales(
            3);
    const MeasureSpotsParameters narrow =
        MeasureSpotsParameters().maximumObjectSizePx(1).minimumDistancePx(1).sigmaMinPx(0.5).sigmaMaxPx(0.5);
    const std::vector<Setting> settings = {
        {"wide halo", wide, "0/1,2/1", "", 256 + 1 + 16},
        {"narrow halo", narrow, "0/1,2/1", "", 1 + 1 + 1},
        {"narrow halo, no ratio", narrow, "", "", 1 + 1 + 1},
        {"narrow halo, long prefix", narrow, "0/1,2/1", std::string(1000, 'p'), 1 + 1 + 1}};
    const std::vector<std::pair<const char*, std::function<int64_t(int64_t, int64_t)>>> inputs = {
        {"every pixel its own object", [](int64_t x, int64_t y) { return packedPixel(x, y); }},
        {"objects of four pixels", [](int64_t x, int64_t y) { return packedPixel(x - x % 2, y - y % 2); }},
        {"no object", [](int64_t, int64_t) { return int64_t{-1}; }}};
    const std::vector<DataType> types(3, DataType::Float32);
    for (const Setting& setting : settings) {
        const OperationPtr op = makeMeasureSpots(MeasureSpotsParameters(setting.parameters)
                                                     .objects("anchors")
                                                     .ratios(setting.ratios)
                                                     .prefix(setting.prefix.c_str()));
        for (const int64_t tile : {int64_t{1}, ts::kWorkingSetTileSizes[0], ts::kWorkingSetTileSizes[1]}) {
            const int64_t side = tile + op->halo().left + op->halo().right;
            // A dot at every fourth pixel along each axis.
            std::vector<std::vector<uint8_t>> planes(
                types.size(), std::vector<uint8_t>(static_cast<size_t>(side * side) * sizeof(float)));
            for (size_t p = 0; p < planes.size(); ++p) {
                for (int64_t i = 0; i < side * side; ++i) {
                    const int64_t x = i % side + static_cast<int64_t>(p);
                    const float v = x % 4 == 0 && i / side % 4 == 0 ? 50.0f : static_cast<float>(x % 3);
                    std::memcpy(&planes[p][static_cast<size_t>(i) * sizeof(float)], &v, sizeof(float));
                }
            }
            for (const auto& input : inputs) {
                ts::WorkingSetAuxiliary anchors = anchorsOf(input.second, side, side);
                anchors.layer = LayerId(2);
                const int64_t peak = ts::measureWorkingSetPeakOn(*op, types, planes, tile, tile,
                                                                 ts::WorkingSetCall::Apply, &anchors,
                                                                 ts::WorkingSetPlacement::Interior);
                const int64_t declared = ts::declaredWorkingSet(*op, tile, tile);
                EXPECT_LE(peak, declared) << setting.name << ", " << input.first << ", tile " << tile
                                          << ": measured " << peak << " ("
                                          << static_cast<double>(peak) / static_cast<double>(side * side)
                                          << " per halo'd pixel)";
                if (std::string(input.first) == "every pixel its own object" && tile > 1) {
                    // The meter saw the response, the two passes and the detector's row
                    // windows, and the map: at least an anchor and its Owned per object.
                    const int64_t response = tile + 2 * setting.margin;
                    EXPECT_GE(peak, response * response * 28 + tile * tile * 64) << setting.name << ", tile " << tile;
                }
            }
        }
    }
    const OperationPtr op = makeMeasureSpots(MeasureSpotsParameters().objects("objects"));
    const OperationCatalog& catalog = OperationCatalog::instance();
    EXPECT_EQ(catalog.workingSetBytesPerLevelPixel("measure.spots"), op->workingSetBytesPerLevelPixel());
    EXPECT_EQ(catalog.workingSetBytesPerTile("measure.spots"), op->workingSetBytesPerTile());
}
