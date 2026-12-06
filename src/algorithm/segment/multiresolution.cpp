// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/measurement_finish.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values MultiresolutionParameters holds, one member per key of the bag.
struct MultiresolutionValues {
    double scale = 50.0;
    double colourWeight = 0.9;
    double compactnessWeight = 0.5;
    std::vector<double> bandWeights; // empty: every band weighs the same
    PartitionSource partition = PartitionSource::InternalWatershed;
    std::string auxiliaryName;
    int32_t seedScalePx = 0; // 0: derived when the run is validated
    int32_t maximumMarkerSpacingPx = 64;
    int64_t minimumRegionSizePx = 0; // 0: no check
    MeasurementSelection measurements = MeasurementSelection::standard();
    std::string targetLayer; // empty: the run's only bound layer
};

struct MultiresolutionParametersAccess {
    // Null for moved-from parameters.
    static const MultiresolutionValues* values(const MultiresolutionParameters& parameters) noexcept;
};

} // namespace detail

class MultiresolutionParameters::Impl : public detail::MultiresolutionValues {};

namespace detail {

const MultiresolutionValues* MultiresolutionParametersAccess::values(
    const MultiresolutionParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.multiresolution";
constexpr const char* const kPartitionSpellings[] = {"InternalWatershed", "AuxiliaryRaster"};
// The largest spacing, as segment.watershed's Drop mode limits it: the halo,
// 2 * spacing + 2, then fits an int32 with room to spare.
constexpr int64_t kMaximumSpacingPx = 536870911;
static_assert(2 * kMaximumSpacingPx + 2 <= std::numeric_limits<int32_t>::max(), "the halo fits an int32");

// Placeholders Task 9 tunes against the allocation meter: the working set of
// one accumulate() or apply() call per halo'd pixel, and what does not scale
// with the tile.
constexpr int64_t kBytesPerPixel = 320;
constexpr int64_t kBytesPerTile = 16384;
// The state an instance holds beyond its seeds: the graph's containers.
constexpr int64_t kStateBytes = 4096;
// The state one seed adds to the region graph: its aggregates, its adjacency
// and the bookkeeping of growth. A placeholder Task 9 tunes.
constexpr int64_t kBytesPerSeed = 384;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void notImplemented() {
    throw InternalError((std::string(kName) + ": not implemented").c_str());
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: the parameters were moved from");
    }
}

int64_t multiplySaturating(int64_t a, int64_t b) {
    if (a <= 0 || b <= 0) {
        return 0;
    }
    if (a > std::numeric_limits<int64_t>::max() / b) {
        return std::numeric_limits<int64_t>::max();
    }
    return a * b;
}

// ceil(sqrt(a)) for a > 0, exactly: q * q >= a > (q - 1) * (q - 1). The
// squares stay within uint64_t, since q is at most 3037000500.
int64_t ceilSqrt(int64_t a) {
    auto q = static_cast<uint64_t>(std::ceil(std::sqrt(static_cast<double>(a))));
    const auto target = static_cast<uint64_t>(a);
    while (q > 1 && (q - 1) * (q - 1) >= target) {
        --q;
    }
    while (q * q < target) {
        ++q;
    }
    return static_cast<int64_t>(q);
}

// The seeds a lattice of spacing @p scale places in @p pixels level pixels,
// whatever their shape: (ceil(sqrt(pixels)) / scale + 2)^2, the + 2 covering
// partial cells on either side. Saturates; 0 for no pixels.
int64_t seedsIn(int64_t pixels, int32_t scale) {
    if (pixels <= 0) {
        return 0;
    }
    const int64_t s = scale < 1 ? 1 : scale;
    const int64_t side = ceilSqrt(pixels) / s + 2;
    return multiplySaturating(side, side);
}

class MultiresolutionOperation : public Operation {
public:
    explicit MultiresolutionOperation(const detail::MultiresolutionValues& p)
        : values_(p), plan_(p.measurements, 0.0, 0.0, true) {
        parameters_.setDouble("scale", p.scale)
            .setDouble("colourWeight", p.colourWeight)
            .setDouble("compactnessWeight", p.compactnessWeight)
            .setString("partitionSource", kPartitionSpellings[static_cast<int32_t>(p.partition)])
            .setString("auxiliaryName", p.auxiliaryName.c_str())
            .setInt("seedScalePx", p.seedScalePx)
            .setInt("maximumMarkerSpacingPx", p.maximumMarkerSpacingPx)
            .setInt("minimumRegionSizePx", p.minimumRegionSizePx)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str());
        if (!p.bandWeights.empty()) {
            parameters_.setDoubleArray("bandWeights", p.bandWeights.data(),
                                       static_cast<int32_t>(p.bandWeights.size()));
        }
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // The colour term sums over the bands, so one accumulator type serves them all.
    bool requiresUniformTypes() const override { return true; }
    // The integer types whose sums of squares stay exact in int64_t aggregates.
    DataTypeSet supportedTypes() const override {
        return DataTypeSet().add(DataType::Byte).add(DataType::Int8).add(DataType::UInt16).add(DataType::Int16);
    }
    // InternalWatershed: a tile pixel's seed depends on markers within the
    // spacing, flooded over a gradient that reads one pixel further; the one
    // more keeps the pixels just beyond in view. AuxiliaryRaster: the partition
    // is given, and a seed's perimeter and shared boundaries need the side
    // neighbours only.
    Halo halo() const override {
        return Halo::uniform(values_.partition == PartitionSource::AuxiliaryRaster
                                 ? 1
                                 : 2 * values_.maximumMarkerSpacingPx + 2);
    }
    DataType outputType(DataType) const override { return DataType::Int32; }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        if (inputPlaneCount < 1 || inputPlaneCount > 1 + detail::kMaxMeasuredPlanes) {
            fail("takes one to four planes");
        }
        if (!values_.bandWeights.empty() && static_cast<int64_t>(values_.bandWeights.size()) != inputPlaneCount) {
            fail("parameter 'bandWeights' must have one weight per input plane");
        }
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

    bool needsGlobalContext() const override { return true; }
    int64_t accumulatedStateBytes(int32_t) const override { return kStateBytes; }
    // The region graph holds one node per seed. A supplied partition is let
    // through at up to twice the lattice's density, so it declares twice.
    int64_t accumulatedStateBytesOver(int64_t levelPixels, int32_t) const override {
        const int64_t perSeed =
            values_.partition == PartitionSource::AuxiliaryRaster ? 2 * kBytesPerSeed : kBytesPerSeed;
        return multiplySaturating(seedsIn(levelPixels, values_.seedScalePx), perSeed);
    }

    void accumulate(const OperationContext&) override { notImplemented(); }
    void combine(const Operation&) override { notImplemented(); }
    void finalizeAccumulation() override { notImplemented(); }
    void apply(OperationContext&) override { notImplemented(); }

private:
    detail::MultiresolutionValues values_;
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

OperationPtr multiresolutionFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    MultiresolutionParameters p;
    p.scale(bag.getDouble("scale", 50.0));
    p.colourWeight(bag.getDouble("colourWeight", 0.9));
    p.compactnessWeight(bag.getDouble("compactnessWeight", 0.5));
    std::vector<double> weights;
    if (bag.getDoubleArray("bandWeights", weights)) {
        if (weights.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
            bag.throwBadValue("bandWeights", "has too many elements");
        }
        p.bandWeights(weights.data(), static_cast<int32_t>(weights.size()));
    }
    p.partitionSource(
        bag.getEnum("partitionSource", PartitionSource::InternalWatershed, kPartitionSpellings, 2));
    p.auxiliaryName(bag.getString("auxiliaryName", ""));
    p.seedScalePx(int32Parameter(bag, "seedScalePx", 0));
    p.maximumMarkerSpacingPx(int32Parameter(bag, "maximumMarkerSpacingPx", 64));
    p.minimumRegionSizePx(bag.getInt("minimumRegionSizePx", 0));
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
    return makeMultiresolutionSegmentation(p);
}

} // namespace

MultiresolutionParameters::MultiresolutionParameters() : impl_(std::make_unique<Impl>()) {}

MultiresolutionParameters::MultiresolutionParameters(const MultiresolutionParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

MultiresolutionParameters::MultiresolutionParameters(MultiresolutionParameters&& other) noexcept = default;

MultiresolutionParameters& MultiresolutionParameters::operator=(const MultiresolutionParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::operator=(MultiresolutionParameters&& other) noexcept = default;

MultiresolutionParameters::~MultiresolutionParameters() = default;

MultiresolutionParameters& MultiresolutionParameters::scale(double scale) {
    checkNotMovedFrom(impl_.get());
    impl_->scale = scale;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::colourWeight(double weight) {
    checkNotMovedFrom(impl_.get());
    impl_->colourWeight = weight;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::compactnessWeight(double weight) {
    checkNotMovedFrom(impl_.get());
    impl_->compactnessWeight = weight;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::bandWeights(const double* weights, int32_t count) {
    checkNotMovedFrom(impl_.get());
    if (count < 0) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'count' must not be negative");
    }
    if (weights == nullptr && count > 0) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'weights' must not be null");
    }
    std::vector<double> copy(weights, weights + count);
    impl_->bandWeights = std::move(copy);
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::partitionSource(PartitionSource source) {
    checkNotMovedFrom(impl_.get());
    impl_->partition = source;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::auxiliaryName(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    if (bindingName == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'auxiliaryName' must not be null");
    }
    impl_->auxiliaryName = bindingName;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::seedScalePx(int32_t scalePx) {
    checkNotMovedFrom(impl_.get());
    impl_->seedScalePx = scalePx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::maximumMarkerSpacingPx(int32_t spacingPx) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumMarkerSpacingPx = spacingPx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::minimumRegionSizePx(int64_t sizePx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumRegionSizePx = sizePx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::targetLayer(const char* layerName) {
    checkNotMovedFrom(impl_.get());
    if (layerName == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'targetLayer' must not be null");
    }
    impl_->targetLayer = layerName;
    return *this;
}

OperationPtr makeMultiresolutionSegmentation(const MultiresolutionParameters& parameters) {
    const detail::MultiresolutionValues* p = detail::MultiresolutionParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    if (!std::isfinite(p->scale) || p->scale <= 0.0) {
        fail("parameter 'scale' must be finite and above 0");
    }
    // Written so that NaN fails too.
    if (!(p->colourWeight >= 0.0 && p->colourWeight <= 1.0)) {
        fail("parameter 'colourWeight' must be from 0 to 1");
    }
    if (!(p->compactnessWeight >= 0.0 && p->compactnessWeight <= 1.0)) {
        fail("parameter 'compactnessWeight' must be from 0 to 1");
    }
    if (!p->bandWeights.empty()) {
        double sum = 0.0;
        for (const double weight : p->bandWeights) {
            if (!std::isfinite(weight) || weight < 0.0) {
                fail("parameter 'bandWeights' must hold finite weights of at least 0");
            }
            sum += weight;
        }
        if (!(sum > 0.0) || !std::isfinite(sum)) {
            fail("parameter 'bandWeights' must have a finite sum above 0");
        }
    }
    if (p->partition != PartitionSource::InternalWatershed && p->partition != PartitionSource::AuxiliaryRaster) {
        fail("parameter 'partitionSource' is not a PartitionSource");
    }
    if (p->partition == PartitionSource::AuxiliaryRaster && p->auxiliaryName.empty()) {
        fail("parameter 'auxiliaryName' must not be empty with AuxiliaryRaster");
    }
    if (p->maximumMarkerSpacingPx < 1 || p->maximumMarkerSpacingPx > kMaximumSpacingPx) {
        fail("parameter 'maximumMarkerSpacingPx' must be from 1 to 536870911");
    }
    if (p->seedScalePx < 0) {
        fail("parameter 'seedScalePx' must not be negative");
    }
    if (p->seedScalePx == 0 && p->partition == PartitionSource::AuxiliaryRaster) {
        fail("parameter 'seedScalePx' must be given with AuxiliaryRaster: nothing derives it before the partition "
             "is read");
    }
    if (p->seedScalePx > p->maximumMarkerSpacingPx) {
        fail("parameter 'seedScalePx' must not exceed maximumMarkerSpacingPx");
    }
    if (p->minimumRegionSizePx < 0) {
        fail("parameter 'minimumRegionSizePx' must not be negative");
    }
    // A derived seed scale is checked when the run resolves it.
    if (p->minimumRegionSizePx > 0 && p->seedScalePx > 0 && p->minimumRegionSizePx < p->seedScalePx) {
        fail("minimumRegionSizePx " +
             std::to_string(p->minimumRegionSizePx) + " is below seedScalePx " + std::to_string(p->seedScalePx) +
             ": the seed scale bounds the finest region");
    }
    return std::make_shared<MultiresolutionOperation>(*p);
}

namespace detail {

OperationFactoryPtr makeMultiresolutionFactory() {
    return std::make_shared<BuiltinFactory>(
        &multiresolutionFromParameters,
        "Baatz M, Schäpe A. Multiresolution segmentation: an optimization approach for high quality multi-scale "
        "image segmentation. Angewandte Geographische Informationsverarbeitung XII, 2000:12–23; the published "
        "fusion factor applied to a supplied partition on a synthetic mosaic of known regions, region count and "
        "per-region area exact",
        "two streaming passes at the analysis level, O(n log n) per halo'd tile for the flood; growth O(E log E) "
        "per iteration over the seed graph's E edges, the node count falling geometrically");
}

} // namespace detail

} // namespace slideio::processor
