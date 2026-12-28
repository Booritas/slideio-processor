// Requirements: UR-SEG-14, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/measure/measure_intensity.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/measurement.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/measurement_kinds.hpp"
#include "detail/sample_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

namespace slideio::processor {

namespace {

// What goes before a measurement name: nothing for an empty prefix, otherwise
// the prefix and one dot, which the prefix may already end in.
std::string namePrefix(std::string prefix) {
    if (!prefix.empty() && prefix.back() == '.') {
        prefix.pop_back();
    }
    return prefix.empty() ? prefix : prefix + ".";
}

MeasurementSelection defaultSelection() {
    return MeasurementSelection()
        .add(MeasurementKind::IntensityMean)
        .add(MeasurementKind::IntensityStdDev)
        .add(MeasurementKind::IntensityMin)
        .add(MeasurementKind::IntensityMax);
}

} // namespace

namespace detail {

// The values MeasureIntensityParameters holds.
struct MeasureIntensityValues {
    std::string objects;
    MeasurementSelection measurements = defaultSelection();
    int32_t maximumObjectSizePx = 256;
    std::string prefix;
};

struct MeasureIntensityParametersAccess {
    // Null for moved-from parameters.
    static const MeasureIntensityValues* values(const MeasureIntensityParameters& parameters) noexcept;
};

} // namespace detail

class MeasureIntensityParameters::Impl : public detail::MeasureIntensityValues {};

namespace detail {

const MeasureIntensityValues*
MeasureIntensityParametersAccess::values(const MeasureIntensityParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "measure.intensity";
constexpr int64_t kMaximumSizePx = 4096;

// What one apply() call allocates beyond its blocks, per pixel of the halo
// rect: the map of the objects the tile owns, at most one per pixel. Per
// object a node of two links, the anchor and its Accumulator (72 under MSVC),
// and the map's buckets (16 each, up to two per node after growth, 48 while
// they are rehashed). The planes are measured one after the other in the same
// map, so their number does not count.
// The meter measures at most 116 per halo'd pixel (MSVC) in
// test_working_set_segment.cpp: every pixel an object of its own, a 257-pixel
// tile, one plane or three.
constexpr int64_t kBytesPerPixel = 72 + 48;
// What does not scale with the tile: the empty map, and the seven measurement
// names of a plane with the temporaries they are built from, ten strings
// whose capacity is at most twice the prefix and 32 characters more.
constexpr int64_t kBytesPerTile = 512 + 10 * (2 * 32 + 64);
constexpr int64_t kBytesPerPrefixByte = 10 * 2;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

const uint8_t* rowOf(const BlockView& view, int32_t plane, int64_t y) {
    return static_cast<const uint8_t*>(view.planeData(plane)) + y * view.planeRowStrideBytes(plane);
}

// One owned object: whether the halo rect cuts it, and its samples in the
// plane being measured, accumulated in double in row-major order, which does
// not depend on the tile.
struct Accumulator {
    bool truncated = false;
    int64_t samples = 0;
    double sum = 0.0;
    double sumOfSquares = 0.0;
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -std::numeric_limits<double>::infinity();

    void clearSamples() {
        const bool cut = truncated;
        *this = Accumulator();
        truncated = cut;
    }
    void add(double v) {
        ++samples;
        sum += v;
        sumOfSquares += v * v;
        minimum = std::min(minimum, v);
        maximum = std::max(maximum, v);
    }
};

using OwnedObjects = std::unordered_map<int64_t, Accumulator>;

class MeasureIntensityOperation : public Operation {
public:
    explicit MeasureIntensityOperation(const detail::MeasureIntensityValues& p)
        : objects_(p.objects),
          size_(p.maximumObjectSizePx),
          namePrefix_(namePrefix(p.prefix)),
          mean_(p.measurements.contains(MeasurementKind::IntensityMean)),
          stddev_(p.measurements.contains(MeasurementKind::IntensityStdDev)),
          minimum_(p.measurements.contains(MeasurementKind::IntensityMin)),
          maximum_(p.measurements.contains(MeasurementKind::IntensityMax)),
          planeMean_(p.measurements.contains(MeasurementKind::PlaneMean)),
          integrated_(p.measurements.contains(MeasurementKind::IntensityIntegrated)) {
        parameters_.setString("objects", p.objects.c_str())
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str())
            .setInt("maximumObjectSizePx", p.maximumObjectSizePx)
            .setString("prefix", p.prefix.c_str());
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // The output planes share one type, so only planes of one type pass through.
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    // An anchor is a vertex, the topmost and then leftmost one, so it can lie
    // one pixel right of every pixel of its object: a pixel of an object of the
    // declared size lies at most that size from the tile, and one more keeps it
    // off the halo rect's sides.
    Halo halo() const override { return Halo::uniform(size_ + 1); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return false; }
    int64_t workingSetBytesPerLevelPixel() const override { return kBytesPerPixel; }
    int64_t workingSetBytesPerTile() const override {
        return kBytesPerTile + kBytesPerPrefixByte * static_cast<int64_t>(namePrefix_.size());
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        if (in.width() != halo.width || in.height() != halo.height) {
            internal("the input does not cover the halo rect");
        }
        if (!(halo.intersected(tile) == tile)) {
            internal("the halo rect does not contain the tile");
        }
        // Everything a run could refuse is checked before anything is asserted.
        const BlockView& anchors = boundObjects(context);
        const LayerId layer = context.auxiliaryLayer(objects_.c_str());
        if (!layer.isValid()) {
            fail("parameter 'objects': the raster bound under '" + objects_ + "' is bound without a layer");
        }
        passThrough(in, context.output(), tile, halo);

        // The halo rect's pixels inside the level, [left, right) x [top, bottom);
        // an unknown level holds every pixel.
        const Rect64 level = context.levelRectAtLevel();
        const bool known = !level.isEmpty();
        const Rect64 inside = known ? halo.intersected(level) : halo;
        if (inside.isEmpty()) {
            return;
        }
        const Rect64 pixels{inside.x - halo.x, inside.y - halo.y, inside.width, inside.height};

        OwnedObjects owned;
        collectOwned(context, anchors, pixels, owned);
        const bool leftInside = !known || halo.x > level.x;
        const bool topInside = !known || halo.y > level.y;
        const bool rightInside = !known || halo.right() < level.right();
        const bool bottomInside = !known || halo.bottom() < level.bottom();
        forEachOwned(anchors, pixels, owned, [&](Accumulator& object, int64_t x, int64_t y) {
            object.truncated = object.truncated || (leftInside && x == 0) || (topInside && y == 0) ||
                               (rightInside && x == halo.width - 1) || (bottomInside && y == halo.height - 1);
        });
        const auto truncated = std::count_if(owned.begin(), owned.end(),
                                             [](const auto& entry) { return entry.second.truncated; });
        if (truncated > 0) {
            context.countTruncatedObjects(static_cast<int64_t>(truncated));
        }

        AnnotationSink* sink = context.annotationSink();
        if (sink == nullptr || owned.empty()) {
            return;
        }
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            for (auto& entry : owned) {
                entry.second.clearSamples();
            }
            const DataType type = in.planeType(p);
            forEachOwned(anchors, pixels, owned, [&](Accumulator& object, int64_t x, int64_t y) {
                const double v = detail::sampleAsDouble(detail::readSample(rowOf(in, p, y), x, type));
                if (!object.truncated && !std::isnan(v)) {
                    object.add(v);
                }
            });
            assertPlane(*sink, layer, p, owned, context.levelScale());
        }
    }

private:
    // The raster bound under `objects`, checked to be one Int64 plane over the
    // halo rect.
    const BlockView& boundObjects(const OperationContext& context) const {
        const BlockView* raster = context.auxiliary(objects_.c_str());
        if (raster == nullptr) {
            fail("parameter 'objects': no raster is bound under '" + objects_ + "'");
        }
        if (raster->planeCount() != 1 || raster->planeType(0) != DataType::Int64) {
            fail("parameter 'objects': the raster bound under '" + objects_ + "' is not one Int64 plane");
        }
        const Rect64 halo = context.haloRectAtLevel();
        if (raster->width() != halo.width || raster->height() != halo.height) {
            internal("the raster bound under '" + objects_ + "' does not cover the halo rect");
        }
        return *raster;
    }

    static void passThrough(const BlockView& in, BlockView& out, const Rect64& tile, const Rect64& halo) {
        if (out.planeCount() != in.planeCount() || out.width() != tile.width || out.height() != tile.height) {
            internal("the output does not match the input's planes over the tile");
        }
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            if (out.planeType(p) != in.planeType(p)) {
                internal("output plane " + std::to_string(p) + " is not of the input's type");
            }
            const int64_t size = dataTypeSizeBytes(in.planeType(p));
            auto* to = static_cast<uint8_t*>(out.planeData(p));
            for (int64_t y = 0; y < tile.height; ++y) {
                std::memcpy(to + y * out.planeRowStrideBytes(p),
                            rowOf(in, p, y + tile.y - halo.y) + (tile.x - halo.x) * size,
                            static_cast<size_t>(tile.width * size));
            }
        }
    }

    static int64_t anchorAt(const uint8_t* row, int64_t x) {
        int64_t anchor = 0;
        std::memcpy(&anchor, row + x * static_cast<int64_t>(sizeof anchor), sizeof anchor);
        return anchor;
    }

    // Enters into @p owned every object with a pixel in @p pixels whose anchor
    // this tile holds and the run's restriction admits. An anchor on or beyond
    // the level's right or bottom edge, which no tile holds, is judged at the
    // level's last pixel; an unknown level moves none.
    static void collectOwned(const OperationContext& context, const BlockView& anchors, const Rect64& pixels,
                             OwnedObjects& owned) {
        const Rect64 level = context.levelRectAtLevel();
        constexpr int64_t kUnbounded = std::numeric_limits<int64_t>::max();
        Point64 end{kUnbounded, kUnbounded};
        if (!level.isEmpty()) {
            end = context.toLevel0(Point64{level.right(), level.bottom()});
        }
        int64_t last = -1;
        for (int64_t y = pixels.y; y < pixels.bottom(); ++y) {
            const uint8_t* row = rowOf(anchors, 0, y);
            for (int64_t x = pixels.x; x < pixels.right(); ++x) {
                const int64_t anchor = anchorAt(row, x);
                if (anchor == last) {
                    continue;
                }
                last = anchor;
                // -1 is no object; the packing is ObjectId::anchorPacked()'s.
                if (anchor >= 0 &&
                    context.admitsAnchor(Point64{std::min(anchor & ((int64_t(1) << 31) - 1), end.x - 1),
                                                 std::min(anchor >> 31, end.y - 1)})) {
                    owned.try_emplace(anchor);
                }
            }
        }
    }

    // Calls visit(accumulator, x, y) for each pixel of @p pixels an owned
    // object holds, in row-major order.
    template <typename Visit>
    static void forEachOwned(const BlockView& anchors, const Rect64& pixels, OwnedObjects& owned,
                             const Visit& visit) {
        int64_t last = -1;
        Accumulator* object = nullptr;
        for (int64_t y = pixels.y; y < pixels.bottom(); ++y) {
            const uint8_t* row = rowOf(anchors, 0, y);
            for (int64_t x = pixels.x; x < pixels.right(); ++x) {
                const int64_t anchor = anchorAt(row, x);
                if (anchor != last) {
                    last = anchor;
                    const auto found = owned.find(anchor);
                    object = found == owned.end() ? nullptr : &found->second;
                }
                if (object != nullptr) {
                    visit(*object, x, y);
                }
            }
        }
    }

    // Asserts the selected figures of plane @p p on every object with a sample.
    // @p levelScale turns a sum of level samples into the integrated intensity.
    void assertPlane(AnnotationSink& sink, LayerId layer, int32_t p, const OwnedObjects& owned,
                     double levelScale) const {
        const std::string index = std::to_string(p);
        const std::string intensity = namePrefix_ + "intensity." + index;
        const std::string meanName = intensity + ".mean";
        const std::string stddevName = intensity + ".stddev";
        const std::string minimumName = intensity + ".min";
        const std::string maximumName = intensity + ".max";
        const std::string planeMeanName = namePrefix_ + "plane." + index + ".mean";
        const std::string integratedName = intensity + ".integrated";
        const std::string planeIntegratedName = namePrefix_ + "plane." + index + ".integrated";
        for (const auto& entry : owned) {
            const Accumulator& object = entry.second;
            if (object.samples == 0) {
                continue;
            }
            const ObjectId id = ObjectId::fromAnchor(
                layer, Point64{entry.first & ((int64_t(1) << 31) - 1), entry.first >> 31});
            // A store refuses a value that is not finite, which infinite
            // samples give.
            const auto put = [&sink, id](bool selected, const std::string& name, double value) {
                if (selected && std::isfinite(value)) {
                    sink.assertMeasurement(id, name.c_str(), value, MeasurementUnit::Intensity);
                }
            };
            // As applyStandardMeasurements() computes them.
            const auto n = static_cast<double>(object.samples);
            const double mean = object.sum / n;
            const double variance = object.sumOfSquares / n - mean * mean;
            put(mean_, meanName, mean);
            // Tested before the clamp, which would turn a NaN into 0.
            if (std::isfinite(variance)) {
                put(stddev_, stddevName, std::sqrt(std::max(0.0, variance)));
            }
            put(minimum_, minimumName, object.minimum);
            put(maximum_, maximumName, object.maximum);
            put(planeMean_, planeMeanName, mean);
            const double integrated = object.sum * levelScale * levelScale;
            put(integrated_, integratedName, integrated);
            put(integrated_ && planeMean_, planeIntegratedName, integrated);
        }
    }

    std::string objects_;
    int32_t size_;
    std::string namePrefix_; // empty, or the prefix and its dot
    bool mean_;
    bool stddev_;
    bool minimum_;
    bool maximum_;
    bool planeMean_;
    bool integrated_;
    OperationParameters parameters_;
};

// Checks the values and creates the operation from them.
OperationPtr makeFrom(const detail::MeasureIntensityValues& p) {
    if (p.objects.empty()) {
        fail("parameter 'objects' must not be empty");
    }
    for (const MeasurementKind kind : {MeasurementKind::Area, MeasurementKind::Perimeter, MeasurementKind::Centroid,
                                       MeasurementKind::BoundingBox, MeasurementKind::Shape}) {
        if (p.measurements.contains(kind)) {
            fail(std::string("parameter 'measurements' selects the geometric kind ") +
                 detail::kMeasurementKindSpellings[static_cast<int32_t>(kind)] +
                 "; only intensity kinds and PlaneMean are measured");
        }
    }
    if (p.maximumObjectSizePx < 1 || p.maximumObjectSizePx > kMaximumSizePx) {
        fail("parameter 'maximumObjectSizePx' must be from 1 to 4096");
    }
    return std::make_shared<MeasureIntensityOperation>(p);
}

OperationPtr measureIntensityFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::MeasureIntensityValues p;
    p.objects = bag.getString("objects", "");
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr && !detail::parseMeasurementSelection(measurements, p.measurements)) {
        bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
    }
    // Checked before it is narrowed to 32 bits.
    const int64_t size = bag.getInt("maximumObjectSizePx", 256);
    if (size < 1 || size > kMaximumSizePx) {
        bag.throwBadValue("maximumObjectSizePx", "must be from 1 to 4096");
    }
    p.maximumObjectSizePx = static_cast<int32_t>(size);
    p.prefix = bag.getString("prefix", "");
    bag.finish();
    return makeFrom(p);
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("MeasureIntensityParameters: the parameters were moved from");
    }
}

void checkNotNull(const char* value, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError(
            (std::string("MeasureIntensityParameters: parameter '") + key + "' must not be null").c_str());
    }
}

} // namespace

MeasureIntensityParameters::MeasureIntensityParameters() : impl_(std::make_unique<Impl>()) {}

MeasureIntensityParameters::MeasureIntensityParameters(const MeasureIntensityParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

MeasureIntensityParameters::MeasureIntensityParameters(MeasureIntensityParameters&& other) noexcept = default;

MeasureIntensityParameters& MeasureIntensityParameters::operator=(const MeasureIntensityParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

MeasureIntensityParameters&
MeasureIntensityParameters::operator=(MeasureIntensityParameters&& other) noexcept = default;

MeasureIntensityParameters::~MeasureIntensityParameters() = default;

MeasureIntensityParameters& MeasureIntensityParameters::objects(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(bindingName, "objects");
    impl_->objects = bindingName;
    return *this;
}

MeasureIntensityParameters& MeasureIntensityParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

MeasureIntensityParameters& MeasureIntensityParameters::maximumObjectSizePx(int32_t size) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumObjectSizePx = size;
    return *this;
}

MeasureIntensityParameters& MeasureIntensityParameters::prefix(const char* text) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(text, "prefix");
    impl_->prefix = text;
    return *this;
}

OperationPtr makeMeasureIntensity(const MeasureIntensityParameters& parameters) {
    const detail::MeasureIntensityValues* p = detail::MeasureIntensityParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    return makeFrom(*p);
}

namespace detail {

OperationFactoryPtr makeMeasureIntensityFactory() {
    // The default bag names no object binding, which the operation refuses; the
    // declarations are those of the defaults with it filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Measures the chain's planes under each object of another layer and asserts the results on it. An object "
            "with parts farther apart than maximumObjectSizePx, or whose halo-side pixels lie under a smaller id, is "
            "measured over the visible pixels within the halo and not counted truncated.",
            {ParameterDescriptor::rasterBinding("objects")
                 .required()
                 .description("The measured layer, bound as the raster of its objects' anchors; not empty"),
             measurementsParameter(formatMeasurementSelection(defaultSelection()).c_str())
                 .description("The measurements asserted on each object: the intensity kinds and PlaneMean; a "
                              "geometric kind is refused"),
             ParameterDescriptor::integer("maximumObjectSizePx")
                 .defaultInt(256)
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumSizePx))
                 .unit("px")
                 .description("Choose it at least the largest object's extent. A larger object seen to reach its "
                              "tile's halo side is skipped and counted truncated; an object with parts farther apart "
                              "than it, or whose halo-side pixels lie under a smaller id, is measured over the "
                              "visible pixels within the halo and not counted truncated"),
             ParameterDescriptor::text("prefix").defaultText("").description(
                 "Put before every measurement name, followed by a dot unless it ends in one; empty: none")}},
        &measureIntensityFromParameters, makeMeasureIntensity(MeasureIntensityParameters().objects("objects")),
        "Analytic: per-object double sums over the pixels the anchor raster assigns",
        "O(n) in the halo pixels plus O(k) in the objects owned");
}

} // namespace detail

} // namespace slideio::processor
