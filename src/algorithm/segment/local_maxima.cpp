// Requirements: UR-SEG-15, UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/standard_measurements.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/region_emit.hpp"
#include "detail/sample_codec.hpp"
#include "detail/sliding_first.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values LocalMaximaParameters holds.
struct LocalMaximaValues {
    int32_t minimumDistancePx = 5;
    double minimumValue = 0.0;
    MeasurementSelection measurements = MeasurementSelection::geometryOnly();
    std::string targetLayer; // empty: the run's only bound layer
};

struct LocalMaximaParametersAccess {
    // Null for moved-from parameters.
    static const LocalMaximaValues* values(const LocalMaximaParameters& parameters) noexcept;
};

} // namespace detail

class LocalMaximaParameters::Impl : public detail::LocalMaximaValues {};

namespace detail {

const LocalMaximaValues* LocalMaximaParametersAccess::values(const LocalMaximaParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.local_maxima";
constexpr int32_t kMaximumDistancePx = 4096;

// What one apply() call allocates beyond the input and output blocks, per pixel
// of the halo'd tile. The detector holds plane 0 as doubles (8), the first pixel
// of each row window (an int32, 4) and the sliding window, an int32 per pixel of
// the halo'd tile's longer side: the shorter side is at least 3 pixels (the halo
// is at least 1), so at most 4 / 3 per pixel, 2. All are freed before anything
// is emitted. The maxima are marked in the Int32 output plane, so their number
// costs nothing, and PlaneMean adds nothing that scales with the tile. The meter
// measures at most 12.5 per halo'd pixel (MSVC) on test_working_set_segment.cpp's
// responses.
constexpr int64_t kBytesPerPixel = 14;
// What does not scale with the tile: one object being emitted, its record and
// the finishing sink's copy with every measurement, as for
// segment.connected_components, and the allocator's overhead on the arrays.
// The meter measures at most 4.3 KiB with every kind and three measured planes.
constexpr int64_t kBytesPerTile = 16384;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("LocalMaximaParameters: the parameters were moved from");
    }
}

// Pixel (x, y) of plane @p plane of @p view, as a double.
double sampleAt(const BlockView& view, int32_t plane, int64_t x, int64_t y) {
    const auto* row = static_cast<const uint8_t*>(view.planeData(plane)) + y * view.planeRowStrideBytes(plane);
    return detail::sampleAsDouble(detail::readSample(row, x, view.planeType(plane)));
}

// The partial of an object whose only sample is @p v; a NaN is skipped, as over larger objects.
IntensityPartial partialOf(double v, int32_t channel) {
    return std::isnan(v) ? IntensityPartial{0, 0.0, 0.0, 0.0, 0.0, channel}
                         : IntensityPartial{1, v, v * v, v, v, channel};
}

class LocalMaximaOperation : public Operation {
public:
    explicit LocalMaximaOperation(const detail::LocalMaximaValues& p)
        : distance_(p.minimumDistancePx), floor_(p.minimumValue), plan_(p.measurements, 0.0, 0.0, true) {
        parameters_.setInt("minimumDistancePx", p.minimumDistancePx)
            .setDouble("minimumValue", p.minimumValue)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str());
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::uniform(distance_); }
    DataType outputType(DataType) const override { return DataType::Int32; }
    // Plane 0 is searched and at most kMaxMeasuredPlanes more are measured;
    // validation calls this.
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
    int64_t workingSetBytesPerLevelPixel() const override { return kBytesPerPixel; }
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
        // Every tile pixel is decided from its whole window.
        if (tile.x - halo.x != distance_ || tile.y - halo.y != distance_ ||
            halo.width != tile.width + 2 * distance_ || halo.height != tile.height + 2 * distance_ ||
            in.width() != halo.width || in.height() != halo.height) {
            throw InternalError((std::string(kName) + ": the input is not the tile grown by the halo").c_str());
        }
        // Pixels are indices within the context, held as int32.
        if (halo.width * halo.height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to label");
        }
        auto* labels = static_cast<int32_t*>(out.planeData(0));
        const int64_t stride = out.planeRowStrideBytes(0) / 4;
        mark(in, context.levelRectAtLevel(), halo, labels, stride);
        emit(context, labels, stride);
    }

private:
    // Writes 1 into @p labels, the tile, at each maximum and 0 elsewhere.
    void mark(const BlockView& in, const Rect64& level, const Rect64& halo, int32_t* labels, int64_t stride) const {
        const int64_t width = halo.width;
        const int64_t height = halo.height;
        // Beyond the level there are no pixels, so what the input holds there
        // is made NaN, which never comes first. An empty rect: level unknown.
        const bool levelKnown = level.width > 0 && level.height > 0;
        std::vector<double> values(static_cast<size_t>(width * height));
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const bool beyond = levelKnown && (halo.x + x < level.x || halo.x + x >= level.x + level.width ||
                                                   halo.y + y < level.y || halo.y + y >= level.y + level.height);
                values[static_cast<size_t>(y * width + x)] =
                    beyond ? std::numeric_limits<double>::quiet_NaN() : sampleAt(in, 0, x, y);
            }
        }
        // By value, descending, then by row and column: a total order on the
        // pixels that are not NaN, and one that does not depend on the tile, so
        // the first pixel of a window is the first of its rows' first pixels.
        const auto precedes = [&values](int32_t a, int32_t b) {
            const double va = values[static_cast<size_t>(a)];
            const double vb = values[static_cast<size_t>(b)];
            return va > vb || (va == vb && a < b);
        };
        std::vector<int32_t> rowFirst(static_cast<size_t>(width * height), -1);
        std::vector<int32_t> window(static_cast<size_t>(std::max(width, height)));
        for (int64_t y = 0; y < height; ++y) {
            const int64_t row = y * width;
            detail::slidingFirst(
                width, distance_, window, precedes,
                [&](int64_t x) {
                    return std::isnan(values[static_cast<size_t>(row + x)]) ? -1 : static_cast<int32_t>(row + x);
                },
                [&](int64_t x, int32_t first) { rowFirst[static_cast<size_t>(row + x)] = first; });
        }
        for (int64_t x = distance_; x < width - distance_; ++x) {
            detail::slidingFirst(
                height, distance_, window, precedes,
                [&](int64_t y) { return rowFirst[static_cast<size_t>(y * width + x)]; },
                [&](int64_t y, int32_t first) {
                    const int64_t i = y * width + x;
                    const bool maximum = first == i && values[static_cast<size_t>(i)] > floor_;
                    labels[(y - distance_) * stride + x - distance_] = maximum ? 1 : 0;
                });
        }
    }

    // Numbers the marked pixels 1.. row by row and emits each as a finished
    // object, on the tile's edge too: one pixel is complete in the tile that
    // holds it. The tile filter drops those the restriction excludes.
    void emit(OperationContext& context, int32_t* labels, int64_t stride) const {
        const Rect64 tile = context.tileRectAtLevel();
        const BlockView& in = context.input();
        const BlockView measured = detail::measuredPlanes(context, 1, kName);
        const double integratedScale = plan_.integratedScale(context.levelScale());
        ObjectSink* sink = context.objectSink();
        int32_t label = 0;
        for (int64_t y = 0; y < tile.height; ++y) {
            for (int64_t x = 0; x < tile.width; ++x) {
                int32_t& pixel = labels[y * stride + x];
                if (pixel == 0) {
                    continue;
                }
                pixel = ++label;
                if (sink == nullptr) {
                    continue;
                }
                // The measured planes, then with PlaneMean every input plane.
                std::array<IntensityPartial, 2 * detail::kMaxMeasuredPlanes + 1> partials{};
                int32_t count = 0;
                for (int32_t p = 0; p < measured.planeCount(); ++p) {
                    partials[static_cast<size_t>(count++)] = partialOf(
                        sampleAt(measured, p, x + distance_, y + distance_), measured.planeSourceChannel(p));
                }
                for (int32_t p = 0; plan_.planeMean() && p < in.planeCount(); ++p) {
                    partials[static_cast<size_t>(count++)] =
                        partialOf(sampleAt(in, p, x + distance_, y + distance_), -(p + 1));
                }
                // Clockwise from the top left corner, as the shared tracer
                // draws a one-pixel region: the normal form.
                const int64_t left = tile.x + x;
                const int64_t top = tile.y + y;
                const std::array<Point64, 4> corners{
                    context.toLevel0(Point64{left, top}), context.toLevel0(Point64{left + 1, top}),
                    context.toLevel0(Point64{left + 1, top + 1}), context.toLevel0(Point64{left, top + 1})};
                Polygon square;
                square.addRing(corners.data(), static_cast<int32_t>(corners.size()), false);
                ObjectRecord record;
                record.setGeometry(square);
                record.setLayer(context.targetLayer());
                applyStandardMeasurements(record.geometry(), partials.data(), count, record.measurements(),
                                          integratedScale);
                sink->emitOwned(std::move(record));
            }
        }
    }

    int32_t distance_;
    double floor_;
    detail::MeasurementPlan plan_;
    OperationParameters parameters_;
};

OperationPtr localMaximaFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    LocalMaximaParameters p;
    const int64_t distance = bag.getInt("minimumDistancePx", 5);
    if (distance < 1 || distance > kMaximumDistancePx) {
        bag.throwBadValue("minimumDistancePx", "must be between 1 and 4096");
    }
    p.minimumDistancePx(static_cast<int32_t>(distance));
    p.minimumValue(bag.getDouble("minimumValue", 0.0));
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr) {
        MeasurementSelection selection;
        if (!detail::parseMeasurementSelection(measurements, selection)) {
            bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
        }
        p.measurements(selection);
    }
    p.targetLayer(bag.getString("targetLayer", ""));
    bag.finish();
    return makeLocalMaxima(p);
}

} // namespace

LocalMaximaParameters::LocalMaximaParameters() : impl_(std::make_unique<Impl>()) {}

LocalMaximaParameters::LocalMaximaParameters(const LocalMaximaParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

LocalMaximaParameters::LocalMaximaParameters(LocalMaximaParameters&& other) noexcept = default;

LocalMaximaParameters& LocalMaximaParameters::operator=(const LocalMaximaParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

LocalMaximaParameters& LocalMaximaParameters::operator=(LocalMaximaParameters&& other) noexcept = default;

LocalMaximaParameters::~LocalMaximaParameters() = default;

LocalMaximaParameters& LocalMaximaParameters::minimumDistancePx(int32_t distancePx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumDistancePx = distancePx;
    return *this;
}

LocalMaximaParameters& LocalMaximaParameters::minimumValue(double value) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumValue = value;
    return *this;
}

LocalMaximaParameters& LocalMaximaParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

LocalMaximaParameters& LocalMaximaParameters::targetLayer(const char* layerName) {
    checkNotMovedFrom(impl_.get());
    if (layerName == nullptr) {
        fail("parameter 'targetLayer' must not be null");
    }
    impl_->targetLayer = layerName;
    return *this;
}

OperationPtr makeLocalMaxima(const LocalMaximaParameters& parameters) {
    const detail::LocalMaximaValues* p = detail::LocalMaximaParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    if (p->minimumDistancePx < 1 || p->minimumDistancePx > kMaximumDistancePx) {
        fail("parameter 'minimumDistancePx' must be between 1 and 4096");
    }
    if (!std::isfinite(p->minimumValue)) {
        fail("parameter 'minimumValue' must be finite");
    }
    return std::make_shared<LocalMaximaOperation>(*p);
}

namespace detail {

OperationFactoryPtr makeLocalMaximaFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Makes a one-pixel object of each local maximum of the first plane above a floor.",
            {ParameterDescriptor::integer("minimumDistancePx")
                 .defaultInt(5)
                 .minimum(1)
                 .maximum(kMaximumDistancePx)
                 .unit("px")
                 .description("Distance within which only the highest pixel is a maximum"),
             ParameterDescriptor::real("minimumValue")
                 .defaultReal(0.0)
                 .description("The value a maximum must be above, in the first plane's units"),
             measurementsParameter(formatMeasurementSelection(MeasurementSelection::geometryOnly()).c_str()),
             targetLayerParameter()}},
        &localMaximaFromParameters,
        "Analytic: known peaks, plateaus, NaN and zeros give exact pixels and measurements; equal to the "
        "definition evaluated per pixel over the whole level, and objects identical to one tile at tile sizes "
        "64, 100 and 257",
        "O(n) in the number of pixels, whatever the distance: one sliding window along the rows and one along "
        "the columns");
}

} // namespace detail

} // namespace slideio::processor
