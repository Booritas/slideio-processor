// Requirements: UR-SEG-21, UR-SEG-14, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/measure/measure_spots.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/measurement.hpp>

#include "detail/bag.hpp"
#include "detail/blob_scales.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/owned_objects.hpp"
#include "detail/sample_codec.hpp"
#include "detail/separable.hpp"
#include "detail/strict_maxima.hpp"
#include "detail/working_set.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values MeasureSpotsParameters holds.
struct MeasureSpotsValues {
    std::string objects;
    double sigmaMinPx = 2.0;
    double sigmaMaxPx = 2.0;
    int32_t scales = 1;
    BlobPolarity polarity = BlobPolarity::Bright;
    int32_t minimumDistancePx = 5;
    double minimumValue = 0.0;
    std::string ratios;
    int32_t maximumObjectSizePx = 256;
    std::string prefix;
};

struct MeasureSpotsParametersAccess {
    // Null for moved-from parameters.
    static const MeasureSpotsValues* values(const MeasureSpotsParameters& parameters) noexcept;
};

} // namespace detail

class MeasureSpotsParameters::Impl : public detail::MeasureSpotsValues {};

namespace detail {

const MeasureSpotsValues* MeasureSpotsParametersAccess::values(const MeasureSpotsParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

namespace owned = detail::owned;

constexpr const char* kName = "measure.spots";
constexpr int32_t kMaximumPx = 4096; // of the distance and of the object size
// In enumerator order.
constexpr const char* const kPolaritySpellings[] = {"Bright", "Dark"};
constexpr int32_t kPolarityCount = 2;

// What one apply() call allocates beyond its blocks, per pixel of the halo
// rect, which holds the response rect; a filter pass's own buffers come on top
// (SeparableFilter::workingSetBytesPerPixel()). The detector and the filter
// share the response, a double (8), which is rounded and masked in place. The
// filter's two passes give a double each (16), kept from plane to plane. The
// detector holds the first pixel of each row window (an int32, 4) and the
// sliding window, an int32 per pixel of the response rect's longer side: the
// shorter side is at least 7 pixels (the margins are at least 3), so at most
// 4 / 7 per pixel, 1. Last the map of the objects the tile owns, at most one per
// pixel: per object a node of two links, the anchor and its Owned (80 under
// MSVC), and the map's buckets (16 each, up to two per node after growth, 48
// while they are rehashed). The planes are measured one after the other in the
// same map and buffers, so their number does not count.
constexpr int64_t kBytesPerPixel = 8 + 16 + 4 + 1 + 80 + 48;
// What does not scale with the tile: the empty map, and the three measurement
// names of a plane with the temporaries they are built from, six strings whose
// capacity is at most twice the prefix and 32 characters more; and the
// allocator's overhead on the five buffers and the pass's own.
constexpr int64_t kBytesPerTile =
    512 + 6 * (2 * 32 + 64) + (5 + detail::SeparableFilter::kWorkingSetBlocks) * detail::kAllocatorBlockOverhead;
constexpr int64_t kBytesPerPrefixByte = 6 * 2;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void failParameter(const char* key, const std::string& problem) {
    fail(std::string("parameter '") + key + "' " + problem);
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

Rect64 grown(const Rect64& rect, int64_t margin) {
    return Rect64{rect.x - margin, rect.y - margin, rect.width + 2 * margin, rect.height + 2 * margin};
}

// One owned object and its spots in the plane being measured.
struct Owned : owned::OwnedBase {
    int64_t spots = 0;
    double sum = 0.0; // of the plane's samples at them
};

using OwnedObjects = std::unordered_map<int64_t, Owned>;

// The buffers reused from plane to plane.
struct Scratch {
    std::vector<double> response; // row-major over the response rect
    std::vector<double> alongX;
    std::vector<double> alongY;
    std::vector<int32_t> rowFirst;
    std::vector<int32_t> window;
};

class MeasureSpotsOperation : public Operation {
public:
    explicit MeasureSpotsOperation(const detail::MeasureSpotsValues& p)
        : objects_(p.objects),
          scales_(detail::makeBlobScales(p.sigmaMinPx, p.sigmaMaxPx, p.scales)),
          polarity_(p.polarity),
          distance_(p.minimumDistancePx),
          floor_(p.minimumValue),
          size_(p.maximumObjectSizePx),
          namePrefix_(owned::namePrefix(p.prefix)) {
        parameters_.setString("objects", p.objects.c_str())
            .setDouble("sigmaMinPx", p.sigmaMinPx)
            .setDouble("sigmaMaxPx", p.sigmaMaxPx)
            .setInt("scales", p.scales)
            .setString("polarity", kPolaritySpellings[static_cast<int32_t>(p.polarity)])
            .setInt("minimumDistancePx", p.minimumDistancePx)
            .setDouble("minimumValue", p.minimumValue)
            .setString("ratios", p.ratios.c_str())
            .setInt("maximumObjectSizePx", p.maximumObjectSizePx)
            .setString("prefix", p.prefix.c_str());
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // The output planes share one type, so only planes of one type pass through.
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return detail::floatFilterTypes(); }
    // The objects' margin, measure.intensity's; around it the window that
    // decides a maximum; around that the kernel.
    Halo halo() const override { return Halo::uniform(size_ + 1 + distance_ + detail::blobReach(scales_)); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return false; }
    int64_t workingSetBytesPerLevelPixel() const override {
        return kBytesPerPixel + scales_.back().alongX.workingSetBytesPerPixel();
    }
    int64_t workingSetBytesPerTile() const override {
        return kBytesPerTile + kBytesPerPrefixByte * static_cast<int64_t>(namePrefix_.size());
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        // Where the objects are walked, and the windows of the maxima there.
        const Rect64 walkRect = grown(tile, int64_t{size_} + 1);
        const Rect64 responseRect = grown(walkRect, distance_);
        const Rect64 readRect = grown(responseRect, detail::blobReach(scales_));
        if (in.width() != halo.width || in.height() != halo.height) {
            internal("the input does not cover the halo rect");
        }
        if (!(halo.intersected(readRect) == readRect)) {
            internal("the halo rect does not hold the tile grown by the halo");
        }
        // Everything a run could refuse is checked before anything is asserted.
        const BlockView& anchors = owned::boundObjects(context, objects_, kName);
        const LayerId layer = context.auxiliaryLayer(objects_.c_str());
        if (!layer.isValid()) {
            fail("parameter 'objects': the raster bound under '" + objects_ + "' is bound without a layer");
        }
        // The detector holds pixels as int32 indices.
        if (responseRect.width * responseRect.height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to search");
        }
        owned::passThrough(in, context.output(), tile, halo, kName);

        const owned::Visible visible = owned::visiblePixels(context, halo, walkRect);
        if (visible.pixels.isEmpty()) {
            return;
        }
        OwnedObjects objects;
        owned::collectOwned(context, anchors, halo, visible.pixels, objects);
        const int64_t truncated = owned::markTruncated(visible, halo, walkRect, anchors, objects);
        if (truncated > 0) {
            context.countTruncatedObjects(truncated);
        }

        AnnotationSink* sink = context.annotationSink();
        if (sink == nullptr || truncated == static_cast<int64_t>(objects.size())) {
            return;
        }
        Scratch scratch;
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            respond(in, p, halo, responseRect, context.levelRectAtLevel(), scratch);
            gather(in, p, anchors, halo, responseRect, objects, scratch);
            assertPlane(*sink, layer, p, objects);
        }
    }

private:
    // Sets scratch.response to what segment.local_maxima reads of the plane's
    // pixel.blob_response: rounded to the type that is stored, and NaN beyond
    // the level. An empty level rect: level unknown.
    void respond(const BlockView& in, int32_t plane, const Rect64& halo, const Rect64& responseRect,
                 const Rect64& level, Scratch& scratch) const {
        std::vector<double>& response = scratch.response;
        response.resize(static_cast<size_t>(responseRect.width * responseRect.height));
        detail::blobResponse(scales_, polarity_, in, plane, halo, responseRect, response.data(), nullptr,
                             scratch.alongX, scratch.alongY);
        const bool rounded = detail::floatFilterOutputType(in.planeType(plane)) == DataType::Float32;
        const Rect64 inside = level.isEmpty() ? responseRect : responseRect.intersected(level);
        size_t at = 0;
        for (int64_t y = responseRect.y; y < responseRect.bottom(); ++y) {
            const bool rowInside = y >= inside.y && y < inside.bottom();
            for (int64_t x = responseRect.x; x < responseRect.right(); ++x, ++at) {
                if (!rowInside || x < inside.x || x >= inside.right()) {
                    response[at] = std::numeric_limits<double>::quiet_NaN();
                } else if (rounded) {
                    response[at] = static_cast<double>(static_cast<float>(response[at]));
                }
            }
        }
    }

    // Counts the spots of scratch.response into the untruncated objects that
    // hold them. The detector judges the pixels of the response rect whose
    // window it holds, which are those of the walk rect, in an order that does
    // not depend on the tile, and so neither does the rounding of the sums.
    void gather(const BlockView& in, int32_t plane, const BlockView& anchors, const Rect64& halo,
                const Rect64& responseRect, OwnedObjects& objects, Scratch& scratch) const {
        for (auto& entry : objects) {
            entry.second.spots = 0;
            entry.second.sum = 0.0;
        }
        const Rect64 local = owned::viewLocal(halo, responseRect);
        const DataType type = in.planeType(plane);
        detail::markStrictMaxima(
            scratch.response, responseRect.width, responseRect.height, distance_, floor_, scratch.rowFirst,
            scratch.window, [&](int64_t x, int64_t y) {
                const auto found = objects.find(owned::anchorAt(owned::rowOf(anchors, 0, local.y + y), local.x + x));
                if (found == objects.end() || found->second.truncated) {
                    return;
                }
                ++found->second.spots;
                found->second.sum += detail::sampleAsDouble(
                    detail::readSample(owned::rowOf(in, plane, local.y + y), local.x + x, type));
            });
    }

    // Asserts the figures of plane @p p on every untruncated object.
    void assertPlane(AnnotationSink& sink, LayerId layer, int32_t p, const OwnedObjects& objects) const {
        const std::string spots = namePrefix_ + "spots." + std::to_string(p);
        const std::string countName = spots + ".count";
        const std::string sumName = spots + ".peak.sum";
        const std::string meanName = spots + ".peak.mean";
        for (const auto& entry : objects) {
            const Owned& object = entry.second;
            if (object.truncated) {
                continue;
            }
            const ObjectId id = owned::objectOf(layer, entry.first);
            const auto count = static_cast<double>(object.spots);
            sink.assertMeasurement(id, countName.c_str(), count, MeasurementUnit::Dimensionless);
            // A store refuses a value that is not finite, which a sum that
            // overflows gives; its mean is not finite either.
            if (!std::isfinite(object.sum)) {
                continue;
            }
            sink.assertMeasurement(id, sumName.c_str(), object.sum, MeasurementUnit::Intensity);
            if (object.spots > 0) {
                sink.assertMeasurement(id, meanName.c_str(), object.sum / count, MeasurementUnit::Intensity);
            }
        }
    }

    std::string objects_;
    std::vector<detail::BlobScale> scales_; // by sigma, the smallest first
    BlobPolarity polarity_;
    int32_t distance_;
    double floor_;
    int32_t size_;
    std::string namePrefix_; // empty, or the prefix and its dot
    OperationParameters parameters_;
};

// Checks the values and creates the operation from them.
OperationPtr makeFrom(const detail::MeasureSpotsValues& p) {
    if (p.objects.empty()) {
        failParameter("objects", "must not be empty");
    }
    detail::checkBlobParameters(kName, p.sigmaMinPx, p.sigmaMaxPx, p.scales, p.polarity);
    if (p.minimumDistancePx < 1 || p.minimumDistancePx > kMaximumPx) {
        failParameter("minimumDistancePx", "must be between 1 and 4096");
    }
    if (!std::isfinite(p.minimumValue)) {
        failParameter("minimumValue", "must be finite");
    }
    if (p.maximumObjectSizePx < 1 || p.maximumObjectSizePx > kMaximumPx) {
        failParameter("maximumObjectSizePx", "must be from 1 to 4096");
    }
    return std::make_shared<MeasureSpotsOperation>(p);
}

// An integer key narrowed to 32 bits; one beyond them becomes their nearest
// end, which every range makeFrom() checks leaves out.
int32_t readInt32(detail::BagReader& bag, const char* key, int32_t fallback) {
    constexpr int64_t kLowest = std::numeric_limits<int32_t>::min();
    constexpr int64_t kHighest = std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(std::clamp(bag.getInt(key, fallback), kLowest, kHighest));
}

OperationPtr measureSpotsFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::MeasureSpotsValues p;
    p.objects = bag.getString("objects", "");
    p.sigmaMinPx = bag.getDouble("sigmaMinPx", p.sigmaMinPx);
    p.sigmaMaxPx = bag.getDouble("sigmaMaxPx", p.sigmaMaxPx);
    p.scales = readInt32(bag, "scales", p.scales);
    p.polarity = bag.getEnum("polarity", p.polarity, kPolaritySpellings, kPolarityCount);
    p.minimumDistancePx = readInt32(bag, "minimumDistancePx", p.minimumDistancePx);
    p.minimumValue = bag.getDouble("minimumValue", p.minimumValue);
    p.ratios = bag.getString("ratios", "");
    p.maximumObjectSizePx = readInt32(bag, "maximumObjectSizePx", p.maximumObjectSizePx);
    p.prefix = bag.getString("prefix", "");
    bag.finish();
    return makeFrom(p);
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("MeasureSpotsParameters: the parameters were moved from");
    }
}

void checkNotNull(const char* value, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError(
            (std::string("MeasureSpotsParameters: parameter '") + key + "' must not be null").c_str());
    }
}

} // namespace

MeasureSpotsParameters::MeasureSpotsParameters() : impl_(std::make_unique<Impl>()) {}

MeasureSpotsParameters::MeasureSpotsParameters(const MeasureSpotsParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

MeasureSpotsParameters::MeasureSpotsParameters(MeasureSpotsParameters&& other) noexcept = default;

MeasureSpotsParameters& MeasureSpotsParameters::operator=(const MeasureSpotsParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::operator=(MeasureSpotsParameters&& other) noexcept = default;

MeasureSpotsParameters::~MeasureSpotsParameters() = default;

MeasureSpotsParameters& MeasureSpotsParameters::objects(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(bindingName, "objects");
    impl_->objects = bindingName;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::sigmaMinPx(double sigma) {
    checkNotMovedFrom(impl_.get());
    impl_->sigmaMinPx = sigma;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::sigmaMaxPx(double sigma) {
    checkNotMovedFrom(impl_.get());
    impl_->sigmaMaxPx = sigma;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::scales(int32_t count) {
    checkNotMovedFrom(impl_.get());
    impl_->scales = count;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::polarity(BlobPolarity polarity) {
    checkNotMovedFrom(impl_.get());
    impl_->polarity = polarity;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::minimumDistancePx(int32_t distancePx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumDistancePx = distancePx;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::minimumValue(double value) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumValue = value;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::ratios(const char* list) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(list, "ratios");
    impl_->ratios = list;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::maximumObjectSizePx(int32_t size) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumObjectSizePx = size;
    return *this;
}

MeasureSpotsParameters& MeasureSpotsParameters::prefix(const char* text) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(text, "prefix");
    impl_->prefix = text;
    return *this;
}

OperationPtr makeMeasureSpots(const MeasureSpotsParameters& parameters) {
    const detail::MeasureSpotsValues* p = detail::MeasureSpotsParametersAccess::values(parameters);
    if (p == nullptr) {
        failParameter("parameters", "was moved from");
    }
    return makeFrom(*p);
}

namespace detail {

OperationFactoryPtr makeMeasureSpotsFactory() {
    // The default bag names no object binding, which the operation refuses; the
    // declarations are those of the defaults with it filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Counts the blob-response local maxima of each plane under each object of another layer, with the sum and "
            "mean of the plane at those pixels, and asserts the results on the objects.",
            {ParameterDescriptor::rasterBinding("objects")
                 .required()
                 .description("The measured layer, bound as the raster of its objects' anchors; not empty"),
             ParameterDescriptor::real("sigmaMinPx")
                 .defaultReal(2.0)
                 .minimum(kMinimumBlobSigma)
                 .unit("px")
                 .description("Smallest scale; a dot of radius R responds most at R / sqrt(2)"),
             ParameterDescriptor::real("sigmaMaxPx")
                 .defaultReal(2.0)
                 .minimum(kMinimumBlobSigma)
                 .unit("px")
                 .description("Largest scale, at least sigmaMinPx and equal to it when scales is 1; the derived "
                              "kernel, 2 * ceil(3 * sigmaMaxPx) + 1, must not exceed 1025"),
             ParameterDescriptor::integer("scales")
                 .defaultInt(1)
                 .minimum(1)
                 .maximum(kMaximumBlobScales)
                 .description("Number of scales, spaced geometrically from sigmaMinPx to sigmaMaxPx inclusive"),
             ParameterDescriptor::enumeration("polarity", kPolaritySpellings, kPolarityCount)
                 .defaultText("Bright")
                 .description("Which dots are counted: bright ones on a darker background, or dark ones on a "
                              "brighter background"),
             ParameterDescriptor::integer("minimumDistancePx")
                 .defaultInt(5)
                 .minimum(1)
                 .maximum(kMaximumPx)
                 .unit("px")
                 .description("Distance within which only the pixel of the highest response is a spot"),
             ParameterDescriptor::real("minimumValue")
                 .defaultReal(0.0)
                 .description("The response a spot must be above, in units of pixel.blob_response"),
             ParameterDescriptor::text("ratios").defaultText("").description(
                 "The count ratios wanted: pairs p/q of plane indices from 0, separated by commas, without spaces; "
                 "empty: none. Recorded only: not checked, and no ratio is asserted yet"),
             ParameterDescriptor::integer("maximumObjectSizePx")
                 .defaultInt(256)
                 .minimum(1)
                 .maximum(kMaximumPx)
                 .unit("px")
                 .description("Choose it at least the largest object's extent. An object seen to reach more than it "
                              "beyond its tile is skipped and counted truncated; one with parts farther apart than "
                              "it, or whose pixels there lie under a smaller id, is measured over the visible pixels "
                              "and not counted truncated"),
             ParameterDescriptor::text("prefix").defaultText("").description(
                 "Put before every measurement name, followed by a dot unless it ends in one; empty: none")}},
        &measureSpotsFromParameters, makeMeasureSpots(MeasureSpotsParameters().objects("objects")),
        "Analytic: synthetic dots of known position and height give exact counts, sums and means",
        "O(n * (k + 1)) per plane for n halo'd pixels and kernel length k: the separable passes per scale, then the "
        "O(n) sliding detector");
}

} // namespace detail

} // namespace slideio::processor
