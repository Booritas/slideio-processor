// Requirements: UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-SEG-8, UR-ALG-6, UR-ALG-8, UR-ALG-9, UR-SEG-11
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/raster_mask.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/flood.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/region_emit.hpp"
#include "detail/region_label.hpp"
#include "detail/region_trace.hpp"
#include "detail/sample_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values WatershedParameters holds.
struct WatershedValues {
    WatershedMarkers markers = WatershedMarkers::LocalMaxima;
    std::string auxiliaryName;
    int32_t minimumMarkerDistancePx = 5;
    int32_t maximumMarkerSpacingPx = 32;
    int64_t minimumAreaPx = 0;
    MeasurementSelection measurements = MeasurementSelection::standard();
    std::string targetLayer; // empty: the run's only bound layer
    std::optional<double> minimumMarkerValue; // absent: every local maximum is a marker
    WatershedUnreached unreached = WatershedUnreached::Fail;
};

struct WatershedParametersAccess {
    // Null for moved-from parameters.
    static const WatershedValues* values(const WatershedParameters& parameters) noexcept;
};

} // namespace detail

class WatershedParameters::Impl : public detail::WatershedValues {};

namespace detail {

const WatershedValues* WatershedParametersAccess::values(const WatershedParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.watershed";
constexpr const char* const kMarkerSpellings[] = {"LocalMaxima", "AuxiliaryRaster"};
constexpr const char* const kUnreachedSpellings[] = {"Fail", "Drop"};
// The largest spacing whose halo, 2 * spacing + 1, an int32 holds.
constexpr int64_t kMaximumSpacingPx = (std::numeric_limits<int32_t>::max() - 1) / 2;
// The same for Drop, whose halo is 4 * spacing + 1.
constexpr int64_t kMaximumDropSpacingPx = (std::numeric_limits<int32_t>::max() - 1) / 4;

// What one apply() call allocates beyond the input and output blocks, per
// pixel of the halo'd tile, objects emitted included: the run's tile filter
// and finishing sink handle each object inside apply(), so their copies count.
// The framework multiplies this figure by the halo'd tile, which the flood
// covers whole; what scales with the tile alone is at most as much per pixel.
// In bytes per halo'd pixel:
// - Flooding: plane 0 as doubles (8) and each pixel's seed (4); then either
//   the markers' sliding-window maxima (4 per pixel, and a window as long as
//   the longer side), freed before flooding, or the queue, one entry per foreground
//   pixel (4), reserved at its final size: 16.
// - Labelling, tracing and emission keep the seeds (4), the doubles and queue
//   freed. The basins' parts are labelled straight into the Int32 output plane
//   with a union-find parent per provisional label, at most one per tile pixel
//   (4), freed before tracing. Then, as for segment.contours, whose regions
//   likewise touch side by side (with AuxiliaryRaster markers every pixel can
//   be its own basin): the traced arrays at most 112 per tile pixel and the
//   join keys 8, with the visited flags (1) and a cursor per object (4) while
//   tracing. Many small objects add one IntensityPartial (48) per object and
//   measured plane, 144 for kMaxMeasuredPlanes (three): 4 + 120 + 144 = 268.
//   One large object adds instead its longest ring's buffer (32) and its
//   polygon growing, 110 under libstdc++'s and libc++'s doubling (see
//   segment.contours): 4 + 120 + 32 + 110 = 266.
// 288 covers both. The meter, which sees the core library's allocations too,
// measures at most 249 per halo'd pixel (MSVC) on the adversarial inputs of
// test_working_set_segment.cpp, at a spacing of 2: 268.4 per tile pixel, the
// small-object bound, on anchor rasters giving every pixel its own basin, or
// a checkerboard of basins, with three measured planes; about 120 on one
// basin with an island of another at every other pixel.
constexpr int64_t kBytesPerPixel = 288;
// What PlaneMean adds when selected: one IntensityPartial (48) per basin and
// input plane, up to four (plane 0 and kMaxMeasuredPlanes more), beside the
// measured planes' own, every tile pixel its own basin at worst: 192 per pixel,
// so 268 + 192 = 460 on the small-object bound, under 288 + 192 = 480. The
// partials are held once, in the emission's array; the records and the
// finishing sink's copy carry up to four more names, one object at a time,
// within kBytesPerTile. The meter measures at most 427 per halo'd pixel (MSVC)
// on the adversarial inputs with "Area,PlaneMean": a checkerboard of four
// anchor values, a 257-pixel tile, three measured planes.
constexpr int64_t kPlaneMeanBytesPerPixel = 192;
// What does not scale with the tile: one object being emitted, its record and
// the finishing sink's copy each holding up to 28 measurements, as for
// segment.connected_components, plus the small arrays of a tile with few
// objects.
constexpr int64_t kBytesPerTile = 16384;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

// The reach failure at level pixel (x, y), the first failing pixel of the
// tile in row order. A pixel some marker reached lies in an object longer
// than the spacing. One no marker reached is ambiguous: its object may have no
// marker at all, or one further than the halo'd context shows; the message
// names both causes and the settings that rule them out. It names parameters,
// never their values.
[[noreturn]] void failReach(bool reached, int64_t x, int64_t y, bool floorSet) {
    const std::string pixel = "level pixel (" + std::to_string(x) + ", " + std::to_string(y) + ")";
    if (reached) {
        fail("the foreground at " + pixel +
             " lies further than maximumMarkerSpacingPx from its marker; set maximumMarkerSpacingPx to at least "
             "the largest width or height of an object");
    }
    fail("no marker within maximumMarkerSpacingPx reaches the foreground at " + pixel +
         ": its object has no marker, because " +
         (floorSet ? "its peak is below minimumMarkerValue or " : "") +
         "a higher object lies within minimumMarkerDistancePx, or it is wider or higher than "
         "maximumMarkerSpacingPx; on a distance transform, open the mask first with an Ellipse element of "
         "radius at least " +
         (floorSet ? "minimumMarkerValue and " : "") +
         "minimumMarkerDistancePx + 1, and set maximumMarkerSpacingPx to at least the largest width or height of "
         "an object");
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("WatershedParameters: the parameters were moved from");
    }
}

int64_t loadInt64(const BlockView& view, int64_t x, int64_t y) {
    int64_t value = 0;
    std::memcpy(&value,
                static_cast<const uint8_t*>(view.planeData(0)) + y * view.planeRowStrideBytes(0) +
                    x * static_cast<int64_t>(sizeof(int64_t)),
                sizeof(value));
    return value;
}

class WatershedOperation : public Operation {
public:
    explicit WatershedOperation(const detail::WatershedValues& p)
        : markers_(p.markers),
          auxiliaryName_(p.auxiliaryName),
          distance_(p.minimumMarkerDistancePx),
          floor_(p.minimumMarkerValue),
          spacing_(p.maximumMarkerSpacingPx),
          unreached_(p.unreached),
          plan_(p.measurements, static_cast<double>(p.minimumAreaPx), 0.0, true) {
        parameters_.setString("markers", kMarkerSpellings[static_cast<int32_t>(p.markers)])
            .setString("auxiliaryName", p.auxiliaryName.c_str())
            .setInt("minimumMarkerDistancePx", p.minimumMarkerDistancePx)
            .setInt("maximumMarkerSpacingPx", p.maximumMarkerSpacingPx)
            .setInt("minimumAreaPx", p.minimumAreaPx)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str());
        if (p.minimumMarkerValue) {
            parameters_.setDouble("minimumMarkerValue", *p.minimumMarkerValue);
        }
        if (p.unreached == WatershedUnreached::Drop) {
            parameters_.setString("unreachedForeground", kUnreachedSpellings[static_cast<int32_t>(p.unreached)]);
        }
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    // A tile pixel's basin depends on markers within the spacing, and their
    // detection on pixels a further minimumMarkerDistancePx (at most the
    // spacing) away; the one more keeps the pixels just beyond in view.
    // In Drop mode a kept pixel's basin can also depend on which front reaches
    // it first along paths within 2 * spacing of it, from seeds within the
    // spacing of those paths, whose detection needs the marker window again:
    // 4 * spacing + 1 (design "Tile invariance: the gate", step 4b). That is
    // an estimate, not a proof; tests/algorithm/test_watershed_model.cpp
    // checks it, and with the old halo bounded claims were tile-dependent.
    Halo halo() const override {
        return Halo::uniform(unreached_ == WatershedUnreached::Drop ? 4 * spacing_ + 1 : 2 * spacing_ + 1);
    }
    DataType outputType(DataType) const override { return DataType::Int32; }
    // Plane 0 is flooded and at most kMaxMeasuredPlanes more are measured,
    // which is what the working set is declared for; validation calls this.
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        detail::checkMeasuredPlaneCount(kName, inputPlaneCount);
        return 1;
    }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return true; }
    bool objectsAreEightConnected() const override { return false; }
    bool finishObject(ObjectRecord& record, const ObjectFinishContext& context) const override {
        return plan_.finish(record, context);
    }
    int64_t workingSetBytesPerLevelPixel() const override {
        return kBytesPerPixel + (plan_.planeMean() ? kPlaneMeanBytesPerPixel : 0);
    }
    int64_t workingSetBytesPerTile() const override { return kBytesPerTile; }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        if (in.planeCount() < 1) {
            throw InternalError((std::string(kName) + ": the input has no plane").c_str());
        }
        detail::checkMeasuredPlaneCount(kName, in.planeCount());
        if (out.planeCount() != 1 || out.planeType(0) != DataType::Int32 || out.width() != tile.width ||
            out.height() != tile.height || out.planeRowStrideBytes(0) % 4 != 0) {
            throw InternalError((std::string(kName) + ": the output is not one Int32 plane of the tile").c_str());
        }
        if (in.width() != halo.width || in.height() != halo.height) {
            throw InternalError((std::string(kName) + ": the input does not cover the halo rect").c_str());
        }
        const BlockView* anchors = nullptr;
        if (markers_ == WatershedMarkers::AuxiliaryRaster) {
            anchors = context.auxiliary(auxiliaryName_.c_str());
            if (anchors == nullptr) {
                fail("parameter 'auxiliaryName' names no bound raster");
            }
            if (anchors->planeCount() != 1 || anchors->planeType(0) != DataType::Int64) {
                fail("parameter 'auxiliaryName' names a raster that is not one Int64 plane");
            }
            if (anchors->width() != halo.width || anchors->height() != halo.height) {
                throw InternalError(
                    (std::string(kName) + ": the auxiliary raster does not cover the halo rect").c_str());
            }
        }
        const int64_t width = halo.width;
        const int64_t height = halo.height;
        // Seeds are pixel indices within the context, held as int32.
        if (width * height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to label");
        }
        const int64_t offsetX = tile.x - halo.x;
        const int64_t offsetY = tile.y - halo.y;

        std::vector<int32_t> seeds(static_cast<size_t>(width * height), detail::kUnreached);
        {
            const std::vector<double> values = readPlane0(in);
            detail::Flood flood(values, seeds, width, height);
            if (anchors == nullptr) {
                flood.detectMaxima(distance_, floor_);
            } else {
                for (int64_t y = 0; y < height; ++y) {
                    for (int64_t x = 0; x < width; ++x) {
                        const int64_t i = y * width + x;
                        if (loadInt64(*anchors, x, y) != -1 && flood.isForeground(i)) {
                            seeds[static_cast<size_t>(i)] = static_cast<int32_t>(i);
                        }
                    }
                }
            }
            flood.run(unreached_ == WatershedUnreached::Drop ? std::optional<int64_t>(spacing_) : std::nullopt);
            // The reach: every foreground pixel of the tile was flooded from a
            // seed within the spacing. Checked before anything is emitted; with
            // Drop only unclaimed pixels can fail it, and they are left out.
            // A restricted run's final pass applies over the whole of every
            // tile it does not skip, and which tiles it skips or evaluates on
            // demand depends on the tile size, so a dropped pixel is counted
            // only where the run's restriction admits it (a null mask admits
            // everything); every dropped pixel is cleared either way.
            const RasterMask* admitted = context.mask();
            int64_t dropped = 0;
            for (int64_t y = 0; y < tile.height; ++y) {
                for (int64_t x = 0; x < tile.width; ++x) {
                    const int64_t i = (y + offsetY) * width + x + offsetX;
                    if (!flood.isForeground(i)) {
                        continue;
                    }
                    const int32_t seed = seeds[static_cast<size_t>(i)];
                    const bool tooFar = seed >= 0 && std::max(std::abs(seed % width - (x + offsetX)),
                                                              std::abs(seed / width - (y + offsetY))) > spacing_;
                    if (seed < 0 || tooFar) {
                        if (unreached_ == WatershedUnreached::Fail) {
                            failReach(seed >= 0, tile.x + x, tile.y + y, floor_.has_value());
                        }
                        // The bounded flood never claims beyond the spacing, so a
                        // claim from too far is a fault in it, not a pixel to drop.
                        if (tooFar) {
                            throw InternalError(
                                (std::string(kName) + ": the bounded flood claimed a pixel beyond the spacing").c_str());
                        }
                        // Drop: the pixel takes no basin, so labelling sees background.
                        seeds[static_cast<size_t>(i)] = detail::kUnreached;
                        if (admitted == nullptr || admitted->test(Point64{tile.x + x, tile.y + y})) {
                            ++dropped;
                        }
                    }
                }
            }
            // Tile pixels only, so a level pixel is counted by exactly one tile,
            // and admitted ones only, so the total does not depend on the tile size.
            if (dropped > 0) {
                context.countDroppedPixels(dropped);
            }
        }

        // A basin's identity, the same in every tile: its marker pixel in level
        // coordinates, or its anchor value.
        const auto keyOf = [&](int32_t seed) -> int64_t {
            const int64_t x = seed % width;
            const int64_t y = seed / width;
            if (anchors != nullptr) {
                return loadInt64(*anchors, x, y);
            }
            return ((halo.y + y) << 31) | (halo.x + x);
        };
        const auto seedAt = [&](int64_t x, int64_t y) {
            return seeds[static_cast<size_t>((y + offsetY) * width + x + offsetX)];
        };
        // Each basin's 4-connected parts within the tile, labelled 1..K, as the
        // tracer requires; every pixel may start a label, since neighbouring
        // basins touch side by side.
        auto* labels = static_cast<int32_t*>(out.planeData(0));
        const int64_t stride = out.planeRowStrideBytes(0) / 4;
        detail::labelRegions(
            labels, stride, tile.width, tile.height, false, tile.width * tile.height, kName,
            [&](int64_t x, int64_t y) { return seedAt(x, y) >= 0; },
            [&](int64_t x, int64_t y, int64_t nx, int64_t ny) {
                const int32_t a = seedAt(x, y);
                const int32_t b = seedAt(nx, ny);
                return a == b || keyOf(a) == keyOf(b);
            });
        const detail::TracedRegions traced = detail::traceRegions(labels, tile.width, tile.height, stride, false);
        // A region's first outer ring starts at the top-left corner of its
        // first pixel, so that pixel gives its basin.
        std::vector<int64_t> keys(traced.regions.size());
        for (size_t r = 0; r < keys.size(); ++r) {
            const Point64 first = *traced.ringPoints(traced.ring(static_cast<int32_t>(r), 0));
            if (labels[first.y * stride + first.x] != traced.regions[r].label) {
                throw InternalError((std::string(kName) + ": a traced ring does not start at its region").c_str());
            }
            keys[r] = keyOf(seedAt(first.x, first.y));
        }
        detail::emitRegions(context, labels, stride, traced, detail::measuredPlanes(context, 1, kName), 0,
                            keys.data(), plan_.planeMean() ? &in : nullptr, nullptr, nullptr,
                            plan_.integratedScale(context.levelScale()));
    }

private:
    // Plane 0 of the halo'd input as doubles: exact for every type but 64-bit
    // integers beyond 2^53 in magnitude.
    static std::vector<double> readPlane0(const BlockView& in) {
        const int64_t width = in.width();
        const int64_t height = in.height();
        const DataType type = in.planeType(0);
        const auto* base = static_cast<const uint8_t*>(in.planeData(0));
        const int64_t inStride = in.planeRowStrideBytes(0);
        std::vector<double> values(static_cast<size_t>(width * height));
        for (int64_t y = 0; y < height; ++y) {
            const uint8_t* row = base + y * inStride;
            for (int64_t x = 0; x < width; ++x) {
                values[static_cast<size_t>(y * width + x)] = detail::sampleAsDouble(detail::readSample(row, x, type));
            }
        }
        return values;
    }

    WatershedMarkers markers_;
    std::string auxiliaryName_;
    int64_t distance_;
    std::optional<double> floor_;
    int32_t spacing_;
    WatershedUnreached unreached_;
    detail::MeasurementPlan plan_;
    OperationParameters parameters_;
};

int32_t int32Parameter(detail::BagReader& bag, const char* key, int32_t fallback) {
    const int64_t value = bag.getInt(key, fallback);
    if (value < std::numeric_limits<int32_t>::min() || value > std::numeric_limits<int32_t>::max()) {
        bag.throwBadValue(key, "is out of range");
    }
    return static_cast<int32_t>(value);
}

OperationPtr watershedFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    WatershedParameters p;
    p.markers(bag.getEnum("markers", WatershedMarkers::LocalMaxima, kMarkerSpellings, 2));
    p.auxiliaryName(bag.getString("auxiliaryName", ""));
    p.minimumMarkerDistancePx(int32Parameter(bag, "minimumMarkerDistancePx", 5));
    p.maximumMarkerSpacingPx(int32Parameter(bag, "maximumMarkerSpacingPx", 32));
    p.minimumAreaPx(bag.getInt("minimumAreaPx", 0));
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr) {
        MeasurementSelection selection;
        if (!detail::parseMeasurementSelection(measurements, selection)) {
            bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
        }
        p.measurements(selection);
    }
    if (bag.contains("minimumMarkerValue")) {
        // Finite already: OperationParameters refuses a non-finite double.
        p.minimumMarkerValue(bag.getDouble("minimumMarkerValue", 0.0));
    }
    p.unreachedForeground(bag.getEnum("unreachedForeground", WatershedUnreached::Fail, kUnreachedSpellings, 2));
    p.targetLayer(bag.getString("targetLayer", ""));
    bag.finish();
    return makeWatershed(p);
}

} // namespace

WatershedParameters::WatershedParameters() : impl_(std::make_unique<Impl>()) {}

WatershedParameters::WatershedParameters(const WatershedParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

WatershedParameters::WatershedParameters(WatershedParameters&& other) noexcept = default;

WatershedParameters& WatershedParameters::operator=(const WatershedParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

WatershedParameters& WatershedParameters::operator=(WatershedParameters&& other) noexcept = default;

WatershedParameters::~WatershedParameters() = default;

WatershedParameters& WatershedParameters::markers(WatershedMarkers markers) {
    checkNotMovedFrom(impl_.get());
    impl_->markers = markers;
    return *this;
}

WatershedParameters& WatershedParameters::auxiliaryName(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    if (bindingName == nullptr) {
        throw InvalidArgumentError("WatershedParameters: parameter 'auxiliaryName' must not be null");
    }
    impl_->auxiliaryName = bindingName;
    return *this;
}

WatershedParameters& WatershedParameters::minimumMarkerDistancePx(int32_t distancePx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumMarkerDistancePx = distancePx;
    return *this;
}

WatershedParameters& WatershedParameters::maximumMarkerSpacingPx(int32_t spacingPx) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumMarkerSpacingPx = spacingPx;
    return *this;
}

WatershedParameters& WatershedParameters::minimumAreaPx(int64_t areaPx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumAreaPx = areaPx;
    return *this;
}

WatershedParameters& WatershedParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

WatershedParameters& WatershedParameters::targetLayer(const char* layerName) {
    checkNotMovedFrom(impl_.get());
    if (layerName == nullptr) {
        throw InvalidArgumentError("WatershedParameters: parameter 'targetLayer' must not be null");
    }
    impl_->targetLayer = layerName;
    return *this;
}

WatershedParameters& WatershedParameters::minimumMarkerValue(double value) {
    checkNotMovedFrom(impl_.get());
    if (!std::isfinite(value)) {
        throw InvalidArgumentError("WatershedParameters: parameter 'minimumMarkerValue' must be finite");
    }
    impl_->minimumMarkerValue = value;
    return *this;
}

WatershedParameters& WatershedParameters::unreachedForeground(WatershedUnreached behaviour) {
    checkNotMovedFrom(impl_.get());
    impl_->unreached = behaviour;
    return *this;
}

OperationPtr makeWatershed(const WatershedParameters& parameters) {
    const detail::WatershedValues* p = detail::WatershedParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    if (p->markers != WatershedMarkers::LocalMaxima && p->markers != WatershedMarkers::AuxiliaryRaster) {
        fail("parameter 'markers' is not a WatershedMarkers");
    }
    if (p->markers == WatershedMarkers::AuxiliaryRaster && p->auxiliaryName.empty()) {
        fail("parameter 'auxiliaryName' must not be empty with AuxiliaryRaster markers");
    }
    if (p->unreached != WatershedUnreached::Fail && p->unreached != WatershedUnreached::Drop) {
        fail("parameter 'unreachedForeground' is not a WatershedUnreached");
    }
    if (p->minimumMarkerValue && p->markers != WatershedMarkers::LocalMaxima) {
        fail("parameter 'minimumMarkerValue' applies only to LocalMaxima markers");
    }
    // Drop's own, narrower limit first, so that every spacing Drop refuses
    // gets Drop's message.
    if (p->unreached == WatershedUnreached::Drop &&
        (p->maximumMarkerSpacingPx < 1 || p->maximumMarkerSpacingPx > kMaximumDropSpacingPx)) {
        fail("parameter 'maximumMarkerSpacingPx' must be from 1 to 536870911 with unreachedForeground Drop");
    }
    if (p->maximumMarkerSpacingPx < 1 || p->maximumMarkerSpacingPx > kMaximumSpacingPx) {
        fail("parameter 'maximumMarkerSpacingPx' must be from 1 to 1073741823");
    }
    if (p->minimumMarkerDistancePx < 1) {
        fail("parameter 'minimumMarkerDistancePx' must be at least 1");
    }
    if (p->minimumMarkerDistancePx > p->maximumMarkerSpacingPx) {
        fail("parameter 'minimumMarkerDistancePx' must not exceed maximumMarkerSpacingPx");
    }
    if (p->minimumAreaPx < 0) {
        fail("parameter 'minimumAreaPx' must not be negative");
    }
    return std::make_shared<WatershedOperation>(*p);
}

namespace detail {

OperationFactoryPtr makeWatershedFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Splits the foreground of the first plane into one object per marker by a watershed.",
            {ParameterDescriptor::enumeration("markers", kMarkerSpellings, 2)
                 .defaultText("LocalMaxima")
                 .description("Where the markers come from: the local maxima of the first plane, or the raster "
                              "auxiliaryName names; AuxiliaryRaster needs auxiliaryName and refuses "
                              "minimumMarkerValue"),
             ParameterDescriptor::rasterBinding("auxiliaryName")
                 .defaultText("")
                 .description("The raster the markers are read from; required, not empty, with markers "
                              "AuxiliaryRaster and unused otherwise"),
             ParameterDescriptor::integer("minimumMarkerDistancePx")
                 .defaultInt(5)
                 .minimum(1)
                 .unit("px")
                 .description("Distance within which only the highest local maximum is a marker; not above "
                              "maximumMarkerSpacingPx"),
             ParameterDescriptor::integer("maximumMarkerSpacingPx")
                 .defaultInt(32)
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumSpacingPx))
                 .unit("px")
                 .description("Largest distance of a foreground pixel from its marker; not below "
                              "minimumMarkerDistancePx, and at most 536870911 with unreachedForeground Drop"),
             ParameterDescriptor::integer("minimumAreaPx")
                 .defaultInt(0)
                 .minimum(0)
                 .unit("px^2")
                 .description("Smallest area of an object that is kept, in level-0 pixels; 0: no lower bound"),
             measurementsParameter(formatMeasurementSelection(MeasurementSelection::standard()).c_str()),
             ParameterDescriptor::real("minimumMarkerValue")
                 .description("Least value of a local maximum that is a marker; given only with markers "
                              "LocalMaxima; absent: every local maximum is a marker"),
             ParameterDescriptor::enumeration("unreachedForeground", kUnreachedSpellings, 2)
                 .defaultText("Fail")
                 .description("What happens to a foreground pixel no marker reaches within "
                              "maximumMarkerSpacingPx: it fails the run or is dropped; Drop limits "
                              "maximumMarkerSpacingPx to 536870911"),
             targetLayerParameter()}},
        &watershedFromParameters,
        "Analytic: touching discs whose distance transform is flooded give one basin each, with areas within 5% "
        "of the disc less half the shared lens and centroids within 1 pixel; plateau markers at their "
        "topmost-leftmost pixel; anchor-raster markers; objects identical to one tile at tile sizes 64, 100 and "
        "257; a region beyond the spacing fails at every tile size",
        "O(n log n) in the pixels of the halo'd tile for the priority flood, O(n) for marker detection and "
        "labelling, plus O(v) in the vertices of the traced rings");
}

} // namespace detail

} // namespace slideio::processor
