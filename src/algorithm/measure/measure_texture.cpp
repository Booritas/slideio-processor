// Requirements: UR-SEG-19, UR-SEG-14, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/measure/measure_texture.hpp>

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
#include "detail/owned_objects.hpp"
#include "detail/sample_codec.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kDefaultFeatures = "Haralick,LocalBinaryPatterns,Entropy,LocalStdDev";
constexpr const char* kDefaultDistances = "1";

} // namespace

namespace detail {

// The values MeasureTextureParameters holds.
struct MeasureTextureValues {
    std::string objects;
    std::string features = kDefaultFeatures;
    int32_t levels = 8;
    std::optional<double> rangeMin; // both or neither
    std::optional<double> rangeMax;
    std::string distancesPx = kDefaultDistances;
    int32_t windowPx = 5;
    int32_t maximumObjectSizePx = 256;
    std::string prefix;
};

struct MeasureTextureParametersAccess {
    // Null for moved-from parameters.
    static const MeasureTextureValues* values(const MeasureTextureParameters& parameters) noexcept;
};

} // namespace detail

class MeasureTextureParameters::Impl : public detail::MeasureTextureValues {};

namespace detail {

const MeasureTextureValues*
MeasureTextureParametersAccess::values(const MeasureTextureParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

namespace owned = detail::owned;

constexpr const char* kName = "measure.texture";
constexpr int32_t kMinimumLevels = 2;
constexpr int32_t kMaximumLevels = 64;
constexpr int32_t kMinimumWindowPx = 3;
constexpr int32_t kMaximumWindowPx = 31;
constexpr int32_t kMaximumDistancePx = 64;
constexpr size_t kMaximumDistances = 8;
constexpr int32_t kMaximumSizePx = 4096;

enum class Feature : int32_t { Haralick, LocalBinaryPatterns, Entropy, LocalStdDev };
// By value of Feature.
constexpr std::array<const char*, 4> kFeatureSpellings = {"Haralick", "LocalBinaryPatterns", "Entropy",
                                                          "LocalStdDev"};
using FeatureSet = std::array<bool, kFeatureSpellings.size()>;

// The co-occurrence statistics of Haralick et al., in the order of Statistics.
constexpr std::array<const char*, 13> kStatisticNames = {
    "angularSecondMoment", "contrast",            "correlation",        "variance",   "inverseDifferenceMoment",
    "sumAverage",          "sumVariance",         "sumEntropy",         "entropy",    "differenceVariance",
    "differenceEntropy",   "informationMeasure1", "informationMeasure2"};
using Statistics = std::array<double, kStatisticNames.size()>;

struct Direction {
    int32_t x;
    int32_t y;
};
// The directions of the pixel pairs, each scaled by the offset distance.
constexpr std::array<Direction, 4> kDirections = {{{1, 0}, {1, 1}, {0, 1}, {-1, 1}}};
// The neighbours of a pixel by their bit in its local binary pattern:
// counter-clockwise from the right one, y pointing down.
constexpr std::array<Direction, 8> kNeighbours = {
    {{1, 0}, {1, -1}, {0, -1}, {-1, -1}, {-1, 0}, {-1, 1}, {0, 1}, {1, 1}}};

// The bins of the local binary patterns: the uniform ones by their number of
// set bits, 0 to 8, and one for every other pattern.
constexpr size_t kPatternBins = 10;
constexpr uint8_t kNonUniformBin = 9;

// The bin of each pattern, the rotation-invariant uniform mapping of Ojala et
// al.: uniform with at most two changes between neighbouring bits, around the
// circle.
constexpr std::array<uint8_t, 256> binsOfPatterns() {
    std::array<uint8_t, 256> bins{};
    for (uint32_t pattern = 0; pattern < 256; ++pattern) {
        uint8_t setBits = 0;
        int32_t changes = 0;
        for (uint32_t bit = 0; bit < 8; ++bit) {
            const uint32_t here = (pattern >> bit) & 1u;
            const uint32_t next = (pattern >> ((bit + 1) % 8)) & 1u;
            setBits = static_cast<uint8_t>(setBits + here);
            changes += here != next ? 1 : 0;
        }
        bins[pattern] = changes <= 2 ? setBits : kNonUniformBin;
    }
    return bins;
}
constexpr std::array<uint8_t, 256> kBinOfPattern = binsOfPatterns();

// What one apply() call allocates beyond its blocks, per pixel of the halo
// rect. First the map of the objects the tile owns, at most one per pixel: per
// object a node of two links, the anchor and its OwnedBase (64 under MSVC), and
// the map's buckets (16 each, up to two per node after growth, 48 while they
// are rehashed). Then the grey level of each pixel of the measured object's
// box, a byte, two with the growth of the vector. The window columns, 24 bytes
// and 48 with growth per column of the box, take at most 10 per pixel of a halo
// rect, whose sides are 5 or more: they fit in the 16 the map frees after its
// last rehash, before any buffer is allocated. The planes are measured one
// after the other in the same map and buffers, so their number does not count.
// The meter measures at most 108 per halo'd pixel (MSVC) in
// test_working_set_segment.cpp where the tile outweighs the rest: every pixel
// an object of its own, a 257-pixel tile, one plane or three.
constexpr int64_t kBytesPerPixel = 64 + 48 + 2;
// What does not scale with the tile. The empty map.
constexpr int64_t kBytesPerTile = 512;
// Per measurement name of a plane, 13 per distance, the ten bins and two more,
// and per temporary they are built from, at most four at once: the FigureName
// (40), its text, whose capacity is at most twice the prefix and 56 characters
// more, and its entry in the figures list (16, 48 while the list grows).
// The meter measures 8.9 KB with the empty map at eight distances, no prefix, and
// 118 bytes more per byte of the prefix.
constexpr int64_t kNamesPerDistance = static_cast<int64_t>(kStatisticNames.size());
constexpr int64_t kOtherNames = static_cast<int64_t>(kPatternBins) + 2 + 4;
constexpr int64_t kBytesPerName = 40 + (2 * 56 + 16) + 48;
constexpr int64_t kBytesPerNameAndPrefixByte = 2;
// The four co-occurrence matrices, of levels x levels doubles each, and by
// level the marginal, the sums (two per level), the differences and the
// histogram. The meter measures 144 KB in all at 64 levels and eight distances,
// one object over the halo rect of a one-pixel tile.
constexpr int64_t kBytesPerSquaredLevel = static_cast<int64_t>(kDirections.size() * sizeof(double));
constexpr int64_t kBytesPerLevel = 5 * static_cast<int64_t>(sizeof(double));

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void failParameter(const char* key, const std::string& problem) {
    fail(std::string("parameter '") + key + "' " + problem);
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

// The items of a comma-separated list; an empty text is one empty item.
std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> items;
    size_t begin = 0;
    for (size_t end = text.find(','); end != std::string::npos; end = text.find(',', begin)) {
        items.push_back(text.substr(begin, end - begin));
        begin = end + 1;
    }
    items.push_back(text.substr(begin));
    return items;
}

FeatureSet parseFeatures(const std::string& list) {
    if (list.empty()) {
        failParameter("features", "must not be empty");
    }
    FeatureSet selected{};
    for (const std::string& item : splitList(list)) {
        const auto found = std::find(kFeatureSpellings.begin(), kFeatureSpellings.end(), item);
        if (found == kFeatureSpellings.end()) {
            failParameter("features", "names an unknown feature '" + item + "'");
        }
        bool& feature = selected[static_cast<size_t>(found - kFeatureSpellings.begin())];
        if (feature) {
            failParameter("features", "repeats '" + item + "'");
        }
        feature = true;
    }
    return selected;
}

std::vector<int32_t> parseDistances(const std::string& list) {
    std::vector<int32_t> distances;
    for (const std::string& item : splitList(list)) {
        int32_t distance = 0;
        const char* end = item.data() + item.size();
        const std::from_chars_result parsed = std::from_chars(item.data(), end, distance);
        const int32_t previous = distances.empty() ? 0 : distances.back();
        if (parsed.ec != std::errc() || parsed.ptr != end || distance <= previous || distance > kMaximumDistancePx ||
            distances.size() == kMaximumDistances) {
            failParameter("distancesPx", "must list one to eight increasing integers between 1 and 64");
        }
        distances.push_back(distance);
    }
    return distances;
}

// The samples of one plane as doubles, by halo-local position.
struct PlaneSamples {
    const BlockView& view;
    int32_t plane;
    DataType type;

    double at(int64_t x, int64_t y) const {
        return detail::sampleAsDouble(detail::readSample(owned::rowOf(view, plane, y), x, type));
    }
};

// What the walk keeps of one owned object.
struct Owned : owned::OwnedBase {};

using OwnedObjects = std::unordered_map<int64_t, Owned>;

struct FigureName {
    std::string text;
    MeasurementUnit unit;
};

using StatisticFigureNames = std::array<FigureName, kStatisticNames.size()>;

// The names of one plane's figures.
struct PlaneNames {
    std::vector<StatisticFigureNames> haralick; // by distance
    std::array<FigureName, kPatternBins> lbp;
    FigureName entropy;
    FigureName localStdDev;
};

using Figures = std::vector<std::pair<const FigureName*, double>>;

// The level of a box pixel that is not the object's or holds NaN.
constexpr uint8_t kOutside = 255;

// One column of the window rows that LocalStdDev slides down an object's box.
struct WindowColumn {
    double sum = 0.0;
    double sumOfSquares = 0.0;
    int32_t pixels = 0;   // of the object
    int32_t infinite = 0; // of them, left out of the sums
};

// The buffers reused from object to object.
struct Scratch {
    std::vector<uint8_t> levelsOfBox; // row-major over the box
    std::vector<int64_t> histogram;
    std::vector<double> matrices; // levels x levels for each of kDirections
    std::vector<double> marginal;
    std::vector<double> sums;        // by i + j
    std::vector<double> differences; // by |i - j|
    std::vector<WindowColumn> columns;
    Figures figures;
};

// One term of a Shannon entropy in bits; 0 for a probability of 0.
double entropyTerm(double probability) {
    return probability > 0.0 ? -probability * std::log2(probability) : 0.0;
}

// The statistics of the symmetric co-occurrence matrix @p p, levels x levels
// and of sum 1. One that is undefined is not finite.
Statistics statisticsOf(const double* p, int32_t levels, Scratch& scratch) {
    const auto count = static_cast<size_t>(levels);
    std::vector<double>& marginal = scratch.marginal;
    std::vector<double>& sums = scratch.sums;
    std::vector<double>& differences = scratch.differences;
    marginal.assign(count, 0.0);
    sums.assign(2 * count - 1, 0.0);
    differences.assign(count, 0.0);

    double angularSecondMoment = 0.0;
    double contrast = 0.0;
    double inverseDifferenceMoment = 0.0;
    double meanProduct = 0.0;
    double entropy = 0.0;
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = 0; j < count; ++j) {
            const double pij = p[i * count + j];
            if (pij == 0.0) {
                continue;
            }
            const size_t difference = i > j ? i - j : j - i;
            const auto squaredDifference = static_cast<double>(difference * difference);
            angularSecondMoment += pij * pij;
            contrast += squaredDifference * pij;
            inverseDifferenceMoment += pij / (1.0 + squaredDifference);
            meanProduct += static_cast<double>(i * j) * pij;
            entropy += entropyTerm(pij);
            marginal[i] += pij;
            sums[i + j] += pij;
            differences[difference] += pij;
        }
    }

    double mean = 0.0;
    double marginalEntropy = 0.0;
    for (size_t i = 0; i < count; ++i) {
        mean += static_cast<double>(i) * marginal[i];
        marginalEntropy += entropyTerm(marginal[i]);
    }
    double variance = 0.0;
    double crossEntropy1 = 0.0; // of the matrix against the product of its margins
    double crossEntropy2 = 0.0; // of that product
    for (size_t i = 0; i < count; ++i) {
        if (marginal[i] == 0.0) {
            continue;
        }
        const double deviation = static_cast<double>(i) - mean;
        variance += deviation * deviation * marginal[i];
        for (size_t j = 0; j < count; ++j) {
            const double product = marginal[i] * marginal[j];
            if (product > 0.0) {
                const double bits = -std::log2(product);
                crossEntropy1 += p[i * count + j] * bits;
                crossEntropy2 += product * bits;
            }
        }
    }

    double sumAverage = 0.0;
    double sumEntropy = 0.0;
    for (size_t k = 0; k < sums.size(); ++k) {
        sumAverage += static_cast<double>(k) * sums[k];
        sumEntropy += entropyTerm(sums[k]);
    }
    double sumVariance = 0.0;
    for (size_t k = 0; k < sums.size(); ++k) {
        const double deviation = static_cast<double>(k) - sumAverage;
        sumVariance += deviation * deviation * sums[k];
    }

    double differenceAverage = 0.0;
    double differenceEntropy = 0.0;
    for (size_t k = 0; k < count; ++k) {
        differenceAverage += static_cast<double>(k) * differences[k];
        differenceEntropy += entropyTerm(differences[k]);
    }
    double differenceVariance = 0.0;
    for (size_t k = 0; k < count; ++k) {
        const double deviation = static_cast<double>(k) - differenceAverage;
        differenceVariance += deviation * deviation * differences[k];
    }

    // Of one level only, the variance and the marginal entropy are exactly 0.
    constexpr double kUndefined = std::numeric_limits<double>::quiet_NaN();
    const double correlation = variance > 0.0 ? (meanProduct - mean * mean) / variance : kUndefined;
    const double informationMeasure1 =
        marginalEntropy > 0.0 ? (entropy - crossEntropy1) / marginalEntropy : kUndefined;
    // Not negative but for rounding.
    const double information = std::max(0.0, crossEntropy2 - entropy);
    const double informationMeasure2 = std::sqrt(1.0 - std::exp(-2.0 * information));
    return {angularSecondMoment, contrast,            correlation,        variance, inverseDifferenceMoment,
            sumAverage,          sumVariance,         sumEntropy,         entropy,  differenceVariance,
            differenceEntropy,   informationMeasure1, informationMeasure2};
}

class MeasureTextureOperation : public Operation {
public:
    MeasureTextureOperation(const detail::MeasureTextureValues& p, const FeatureSet& features,
                            std::vector<int32_t> distances)
        : objects_(p.objects),
          features_(features),
          levels_(p.levels),
          rangeMin_(p.rangeMin),
          rangeMax_(p.rangeMax),
          distances_(std::move(distances)),
          window_(p.windowPx),
          size_(p.maximumObjectSizePx),
          namePrefix_(owned::namePrefix(p.prefix)) {
        parameters_.setString("objects", p.objects.c_str())
            .setString("features", p.features.c_str())
            .setInt("levels", p.levels)
            .setString("distancesPx", p.distancesPx.c_str())
            .setInt("windowPx", p.windowPx)
            .setInt("maximumObjectSizePx", p.maximumObjectSizePx)
            .setString("prefix", p.prefix.c_str());
        if (p.rangeMin && p.rangeMax) {
            parameters_.setDouble("rangeMin", *p.rangeMin).setDouble("rangeMax", *p.rangeMax);
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // The output planes share one type, so only planes of one type pass through.
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    // One more than the declared size, as measure.intensity's: an anchor can lie
    // one pixel right of every pixel of its object.
    Halo halo() const override { return Halo::uniform(size_ + 1); }
    DataType outputType(DataType inputType) const override { return inputType; }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return false; }
    int64_t workingSetBytesPerLevelPixel() const override { return kBytesPerPixel; }
    int64_t workingSetBytesPerTile() const override {
        const int64_t names = kNamesPerDistance * static_cast<int64_t>(distances_.size()) + kOtherNames;
        const int64_t prefixBytes = kBytesPerNameAndPrefixByte * static_cast<int64_t>(namePrefix_.size());
        return kBytesPerTile + names * (kBytesPerName + prefixBytes) + kBytesPerLevel * levels_ +
               kBytesPerSquaredLevel * levels_ * levels_;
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
        const BlockView& anchors = owned::boundObjects(context, objects_, kName);
        const LayerId layer = context.auxiliaryLayer(objects_.c_str());
        if (!layer.isValid()) {
            fail("parameter 'objects': the raster bound under '" + objects_ + "' is bound without a layer");
        }
        owned::passThrough(in, context.output(), tile, halo, kName);

        const owned::Visible visible = owned::visiblePixels(context, halo);
        if (visible.pixels.isEmpty()) {
            return;
        }
        OwnedObjects objects;
        owned::collectOwned(context, anchors, visible.pixels, objects);
        const int64_t truncated = owned::markTruncated(visible, halo, anchors, objects);
        if (truncated > 0) {
            context.countTruncatedObjects(truncated);
        }

        AnnotationSink* sink = context.annotationSink();
        if (sink == nullptr || objects.empty()) {
            return;
        }
        Scratch scratch;
        for (int32_t p = 0; p < in.planeCount(); ++p) {
            const PlaneSamples samples{in, p, in.planeType(p)};
            const std::string texture = namePrefix_ + "texture." + std::to_string(p);
            const PlaneNames names{haralickNames(texture),
                                   lbpNames(texture),
                                   {texture + ".entropy", MeasurementUnit::Dimensionless},
                                   {texture + ".localStdDev", MeasurementUnit::Intensity}};
            for (const auto& entry : objects) {
                if (entry.second.truncated) {
                    continue;
                }
                measureObject(samples, anchors, entry.first, entry.second.box, names, scratch);
                put(*sink, owned::objectOf(layer, entry.first), scratch.figures);
            }
        }
    }

private:
    bool selected(Feature feature) const { return features_[static_cast<size_t>(feature)]; }

    // The names of the Haralick figures at each distance; none when not selected.
    std::vector<StatisticFigureNames> haralickNames(const std::string& texture) const {
        std::vector<StatisticFigureNames> names;
        if (!selected(Feature::Haralick)) {
            return names;
        }
        names.resize(distances_.size());
        for (size_t d = 0; d < distances_.size(); ++d) {
            const std::string stem = texture + ".haralick." + std::to_string(distances_[d]) + ".";
            for (size_t s = 0; s < kStatisticNames.size(); ++s) {
                names[d][s] = FigureName{stem + kStatisticNames[s], MeasurementUnit::Dimensionless};
            }
        }
        return names;
    }

    static std::array<FigureName, kPatternBins> lbpNames(const std::string& texture) {
        std::array<FigureName, kPatternBins> names;
        for (size_t bin = 0; bin < names.size(); ++bin) {
            names[bin] = FigureName{texture + ".lbp." + std::to_string(bin), MeasurementUnit::Dimensionless};
        }
        return names;
    }

    // Fills scratch.figures with the selected figures of the object @p anchor,
    // whose pixels lie in @p box, in one plane.
    void measureObject(const PlaneSamples& samples, const BlockView& anchors, int64_t anchor, const Rect64& box,
                       const PlaneNames& names, Scratch& scratch) const {
        scratch.figures.clear();
        const std::optional<double> mean = quantise(samples, anchors, anchor, box, scratch.levelsOfBox);
        if (!mean) {
            return;
        }
        if (selected(Feature::Haralick)) {
            for (size_t d = 0; d < distances_.size(); ++d) {
                haralickOf(box, distances_[d], names.haralick[d], scratch);
            }
        }
        if (selected(Feature::LocalBinaryPatterns)) {
            lbpOf(samples, box, names, scratch);
        }
        if (selected(Feature::Entropy)) {
            entropyOf(names, scratch);
        }
        if (selected(Feature::LocalStdDev)) {
            localStdDevOf(samples, box, *mean, names, scratch);
        }
    }

    // Sets @p levelsOfBox to the grey level of each pixel of @p box, kOutside
    // where the pixel is not the object's or holds NaN. Returns the mean
    // of the object's finite samples; none, with the levels unset, when it has
    // none.
    std::optional<double> quantise(const PlaneSamples& samples, const BlockView& anchors, int64_t anchor,
                                   const Rect64& box, std::vector<uint8_t>& levelsOfBox) const {
        levelsOfBox.assign(static_cast<size_t>(box.width * box.height), kOutside);
        double lowest = std::numeric_limits<double>::infinity();
        double highest = -std::numeric_limits<double>::infinity();
        double sum = 0.0;
        int64_t finite = 0;
        size_t at = 0;
        for (int64_t y = box.y; y < box.bottom(); ++y) {
            const uint8_t* row = owned::rowOf(anchors, 0, y);
            for (int64_t x = box.x; x < box.right(); ++x, ++at) {
                if (owned::anchorAt(row, x) != anchor) {
                    continue;
                }
                const double v = samples.at(x, y);
                if (std::isnan(v)) {
                    continue;
                }
                levelsOfBox[at] = 0;
                if (std::isfinite(v)) {
                    lowest = std::min(lowest, v);
                    highest = std::max(highest, v);
                    sum += v;
                    ++finite;
                }
            }
        }
        if (finite == 0) {
            return std::nullopt;
        }
        // Clamped, so the mean of a uniform object is its sample exactly.
        const double mean = std::clamp(sum / static_cast<double>(finite), lowest, highest);
        const double lo = rangeMin_.value_or(lowest);
        const double hi = rangeMax_.value_or(highest);
        if (lo == hi) {
            return mean;
        }
        // Halved when the span of the range is more than a double can hold.
        const double scale = std::isfinite(hi - lo) ? 1.0 : 0.5;
        const double span = hi * scale - lo * scale;
        at = 0;
        for (int64_t y = box.y; y < box.bottom(); ++y) {
            for (int64_t x = box.x; x < box.right(); ++x, ++at) {
                if (levelsOfBox[at] == kOutside) {
                    continue;
                }
                const double v = std::clamp(samples.at(x, y), lo, hi);
                const double above = v * scale - lo * scale;
                // Multiplied first, so a sample on a level's lower boundary is not rounded
                // below it; divided first where the product is more than a double can hold.
                const double product = above * levels_;
                const double position = std::isfinite(product) ? product / span : above / span * levels_;
                // Not negative, so the conversion rounds down.
                const auto level = static_cast<int32_t>(position);
                levelsOfBox[at] = static_cast<uint8_t>(std::min(level, levels_ - 1));
            }
        }
        return mean;
    }

    // The co-occurrence statistics of the pixel pairs @p distance apart, both
    // in the object: of each, the mean over the directions where it is finite.
    void haralickOf(const Rect64& box, int32_t distance, const StatisticFigureNames& names,
                    Scratch& scratch) const {
        const auto levels = static_cast<size_t>(levels_);
        const size_t cells = levels * levels;
        scratch.matrices.assign(kDirections.size() * cells, 0.0);
        std::array<int64_t, kDirections.size()> pairs{};
        const uint8_t* levelsOfBox = scratch.levelsOfBox.data();
        for (int64_t y = 0; y < box.height; ++y) {
            for (int64_t x = 0; x < box.width; ++x) {
                const uint8_t a = levelsOfBox[y * box.width + x];
                if (a == kOutside) {
                    continue;
                }
                for (size_t d = 0; d < kDirections.size(); ++d) {
                    const int64_t otherX = x + int64_t{distance} * kDirections[d].x;
                    const int64_t otherY = y + int64_t{distance} * kDirections[d].y;
                    if (otherX < 0 || otherX >= box.width || otherY >= box.height) {
                        continue;
                    }
                    const uint8_t b = levelsOfBox[otherY * box.width + otherX];
                    if (b == kOutside) {
                        continue;
                    }
                    double* matrix = scratch.matrices.data() + d * cells;
                    matrix[a * levels + b] += 1.0;
                    matrix[b * levels + a] += 1.0;
                    ++pairs[d];
                }
            }
        }

        Statistics totals{};
        std::array<int32_t, kStatisticNames.size()> directions{};
        for (size_t d = 0; d < kDirections.size(); ++d) {
            if (pairs[d] == 0) {
                continue;
            }
            double* matrix = scratch.matrices.data() + d * cells;
            const double entries = 2.0 * static_cast<double>(pairs[d]);
            std::for_each(matrix, matrix + cells, [entries](double& cell) { cell /= entries; });
            const Statistics statistics = statisticsOf(matrix, levels_, scratch);
            for (size_t s = 0; s < statistics.size(); ++s) {
                if (std::isfinite(statistics[s])) {
                    totals[s] += statistics[s];
                    ++directions[s];
                }
            }
        }
        for (size_t s = 0; s < totals.size(); ++s) {
            if (directions[s] > 0) {
                scratch.figures.emplace_back(&names[s], totals[s] / directions[s]);
            }
        }
    }

    // The shares of the pattern bins among the pixels whose eight neighbours
    // all lie in the object, from the samples as they are.
    void lbpOf(const PlaneSamples& samples, const Rect64& box, const PlaneNames& names, Scratch& scratch) const {
        const uint8_t* levelsOfBox = scratch.levelsOfBox.data();
        const auto inObject = [&](int64_t x, int64_t y) { return levelsOfBox[y * box.width + x] != kOutside; };
        std::array<int64_t, kPatternBins> counts{};
        int64_t pixels = 0;
        // A pixel on the box's border has a neighbour outside the object.
        for (int64_t y = 1; y < box.height - 1; ++y) {
            for (int64_t x = 1; x < box.width - 1; ++x) {
                if (!inObject(x, y) || !std::all_of(kNeighbours.begin(), kNeighbours.end(), [&](const Direction& to) {
                        return inObject(x + to.x, y + to.y);
                    })) {
                    continue;
                }
                const double centre = samples.at(box.x + x, box.y + y);
                uint32_t pattern = 0;
                for (size_t bit = 0; bit < kNeighbours.size(); ++bit) {
                    const Direction& to = kNeighbours[bit];
                    if (samples.at(box.x + x + to.x, box.y + y + to.y) >= centre) {
                        pattern |= 1u << bit;
                    }
                }
                ++counts[kBinOfPattern[pattern]];
                ++pixels;
            }
        }
        if (pixels == 0) {
            return;
        }
        for (size_t bin = 0; bin < counts.size(); ++bin) {
            scratch.figures.emplace_back(&names.lbp[bin],
                                         static_cast<double>(counts[bin]) / static_cast<double>(pixels));
        }
    }

    // The Shannon entropy of the grey levels, in bits.
    void entropyOf(const PlaneNames& names, Scratch& scratch) const {
        scratch.histogram.assign(static_cast<size_t>(levels_), 0);
        int64_t pixels = 0;
        for (const uint8_t level : scratch.levelsOfBox) {
            if (level != kOutside) {
                ++scratch.histogram[level];
                ++pixels;
            }
        }
        double entropy = 0.0;
        for (const int64_t count : scratch.histogram) {
            if (count > 0) {
                const double share = static_cast<double>(count) / static_cast<double>(pixels);
                entropy -= share * std::log2(share);
            }
        }
        scratch.figures.emplace_back(&names.entropy, entropy);
    }

    // The mean deviation of the windows that lie wholly in the object, over
    // sums that slide down the box by rows and along it by columns. The samples
    // are taken from @p centre, the object's mean, which leaves the deviations
    // as they are and keeps the squares, and so their rounding, small.
    void localStdDevOf(const PlaneSamples& samples, const Rect64& box, double centre, const PlaneNames& names,
                       Scratch& scratch) const {
        if (box.width < window_ || box.height < window_) {
            return;
        }
        scratch.columns.assign(static_cast<size_t>(box.width), WindowColumn());
        // Adds the box's row @p row to the columns, or takes it out (-1).
        const auto slideRow = [&](int64_t row, int32_t sign) {
            const uint8_t* levels = scratch.levelsOfBox.data() + row * box.width;
            for (int64_t x = 0; x < box.width; ++x) {
                if (levels[x] == kOutside) {
                    continue;
                }
                WindowColumn& column = scratch.columns[static_cast<size_t>(x)];
                column.pixels += sign;
                const double v = samples.at(box.x + x, box.y + row) - centre;
                // An infinity in the sums could not be taken out again.
                if (!std::isfinite(v * v)) {
                    column.infinite += sign;
                    continue;
                }
                column.sum += sign * v;
                column.sumOfSquares += sign * (v * v);
            }
        };
        const int32_t windowPixels = window_ * window_;
        double sumOfDeviations = 0.0;
        int64_t windows = 0;
        for (int64_t row = 0; row < box.height; ++row) {
            slideRow(row, 1);
            if (row >= window_) {
                slideRow(row - window_, -1);
            }
            if (row < window_ - 1) {
                continue;
            }
            WindowColumn window;
            const auto slideColumn = [&](int64_t x, int32_t sign) {
                const WindowColumn& column = scratch.columns[static_cast<size_t>(x)];
                window.sum += sign * column.sum;
                window.sumOfSquares += sign * column.sumOfSquares;
                window.pixels += sign * column.pixels;
                window.infinite += sign * column.infinite;
            };
            for (int64_t x = 0; x < box.width; ++x) {
                slideColumn(x, 1);
                if (x >= window_) {
                    slideColumn(x - window_, -1);
                }
                if (window.pixels != windowPixels) {
                    continue;
                }
                if (window.infinite > 0) {
                    return; // no finite deviation, so no finite mean
                }
                const double mean = window.sum / windowPixels;
                const double variance = window.sumOfSquares / windowPixels - mean * mean;
                // Tested before the clamp, which would turn the NaN that an
                // overflown sum leaves into 0.
                if (!std::isfinite(variance)) {
                    return;
                }
                sumOfDeviations += std::sqrt(std::max(0.0, variance));
                ++windows;
            }
        }
        if (windows > 0) {
            scratch.figures.emplace_back(&names.localStdDev, sumOfDeviations / static_cast<double>(windows));
        }
    }

    // Asserts @p figures on @p id. A store refuses a value that is not finite.
    static void put(AnnotationSink& sink, ObjectId id, const Figures& figures) {
        for (const auto& figure : figures) {
            if (std::isfinite(figure.second)) {
                sink.assertMeasurement(id, figure.first->text.c_str(), figure.second, figure.first->unit);
            }
        }
    }

    std::string objects_;
    FeatureSet features_;
    int32_t levels_;
    std::optional<double> rangeMin_;
    std::optional<double> rangeMax_;
    std::vector<int32_t> distances_;
    int32_t window_;
    int32_t size_;
    std::string namePrefix_; // empty, or the prefix and its dot
    OperationParameters parameters_;
};

void checkRange(const std::optional<double>& minimum, const std::optional<double>& maximum) {
    if (!minimum && !maximum) {
        return;
    }
    if (!minimum || !maximum) {
        failParameter(minimum ? "rangeMin" : "rangeMax", "is set alone; rangeMin and rangeMax are set together");
    }
    if (!std::isfinite(*minimum)) {
        failParameter("rangeMin", "must be finite");
    }
    if (!std::isfinite(*maximum)) {
        failParameter("rangeMax", "must be finite");
    }
    if (*maximum <= *minimum) {
        failParameter("rangeMax", "must be above rangeMin");
    }
}

// Checks the values and creates the operation from them.
OperationPtr makeFrom(const detail::MeasureTextureValues& p) {
    if (p.objects.empty()) {
        failParameter("objects", "must not be empty");
    }
    const FeatureSet features = parseFeatures(p.features);
    if (p.levels < kMinimumLevels || p.levels > kMaximumLevels) {
        failParameter("levels", "must be between 2 and 64");
    }
    checkRange(p.rangeMin, p.rangeMax);
    std::vector<int32_t> distances = parseDistances(p.distancesPx);
    if (p.windowPx < kMinimumWindowPx || p.windowPx > kMaximumWindowPx || p.windowPx % 2 == 0) {
        failParameter("windowPx", "must be odd and between 3 and 31");
    }
    if (p.maximumObjectSizePx < 1 || p.maximumObjectSizePx > kMaximumSizePx) {
        failParameter("maximumObjectSizePx", "must be between 1 and 4096");
    }
    return std::make_shared<MeasureTextureOperation>(p, features, std::move(distances));
}

// An integer key narrowed to 32 bits; one beyond them becomes their nearest
// end, which every range makeFrom() checks leaves out.
int32_t readInt32(detail::BagReader& bag, const char* key, int32_t fallback) {
    constexpr int64_t kLowest = std::numeric_limits<int32_t>::min();
    constexpr int64_t kHighest = std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(std::clamp(bag.getInt(key, fallback), kLowest, kHighest));
}

std::optional<double> readOptional(detail::BagReader& bag, const char* key) {
    if (!bag.contains(key)) {
        return std::nullopt;
    }
    return bag.getDouble(key, 0.0);
}

OperationPtr measureTextureFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::MeasureTextureValues p;
    p.objects = bag.getString("objects", "");
    p.features = bag.getString("features", kDefaultFeatures);
    p.levels = readInt32(bag, "levels", p.levels);
    p.rangeMin = readOptional(bag, "rangeMin");
    p.rangeMax = readOptional(bag, "rangeMax");
    p.distancesPx = bag.getString("distancesPx", kDefaultDistances);
    p.windowPx = readInt32(bag, "windowPx", p.windowPx);
    p.maximumObjectSizePx = readInt32(bag, "maximumObjectSizePx", p.maximumObjectSizePx);
    p.prefix = bag.getString("prefix", "");
    bag.finish();
    return makeFrom(p);
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("MeasureTextureParameters: the parameters were moved from");
    }
}

void checkNotNull(const char* value, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError(
            (std::string("MeasureTextureParameters: parameter '") + key + "' must not be null").c_str());
    }
}

} // namespace

MeasureTextureParameters::MeasureTextureParameters() : impl_(std::make_unique<Impl>()) {}

MeasureTextureParameters::MeasureTextureParameters(const MeasureTextureParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

MeasureTextureParameters::MeasureTextureParameters(MeasureTextureParameters&& other) noexcept = default;

MeasureTextureParameters& MeasureTextureParameters::operator=(const MeasureTextureParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::operator=(MeasureTextureParameters&& other) noexcept = default;

MeasureTextureParameters::~MeasureTextureParameters() = default;

MeasureTextureParameters& MeasureTextureParameters::objects(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(bindingName, "objects");
    impl_->objects = bindingName;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::features(const char* list) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(list, "features");
    impl_->features = list;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::levels(int32_t levels) {
    checkNotMovedFrom(impl_.get());
    impl_->levels = levels;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::range(double minimum, double maximum) {
    checkNotMovedFrom(impl_.get());
    impl_->rangeMin = minimum;
    impl_->rangeMax = maximum;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::distancesPx(const char* list) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(list, "distancesPx");
    impl_->distancesPx = list;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::windowPx(int32_t side) {
    checkNotMovedFrom(impl_.get());
    impl_->windowPx = side;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::maximumObjectSizePx(int32_t size) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumObjectSizePx = size;
    return *this;
}

MeasureTextureParameters& MeasureTextureParameters::prefix(const char* text) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(text, "prefix");
    impl_->prefix = text;
    return *this;
}

OperationPtr makeMeasureTexture(const MeasureTextureParameters& parameters) {
    const detail::MeasureTextureValues* p = detail::MeasureTextureParametersAccess::values(parameters);
    if (p == nullptr) {
        failParameter("parameters", "was moved from");
    }
    return makeFrom(*p);
}

namespace detail {

OperationFactoryPtr makeMeasureTextureFactory() {
    // The default bag names no object binding, which the operation refuses; the
    // declarations are those of the defaults with it filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Measures the texture of the chain's planes under each object of another layer and asserts the results on "
            "it: the Haralick co-occurrence statistics at each offset distance, averaged over the four directions; the "
            "local binary pattern histogram; the grey-level entropy; and the mean local standard deviation. Only "
            "pixels inside the object count. The grey levels span each object's own sample range unless rangeMin and "
            "rangeMax fix it. An object with parts farther apart than maximumObjectSizePx, or whose halo-side pixels "
            "lie under a smaller id, is measured over the visible pixels within the halo and not counted truncated.",
            {ParameterDescriptor::rasterBinding("objects")
                 .required()
                 .description("The measured layer, bound as the raster of its objects' anchors; not empty"),
             ParameterDescriptor::text("features")
                 .defaultText(kDefaultFeatures)
                 .description("The figures asserted on each object: one or more of Haralick, LocalBinaryPatterns, "
                              "Entropy and LocalStdDev, separated by commas, without spaces or repeats"),
             ParameterDescriptor::integer("levels")
                 .defaultInt(8)
                 .minimum(kMinimumLevels)
                 .maximum(kMaximumLevels)
                 .description("The number of grey levels the samples are quantised to for Haralick and Entropy"),
             ParameterDescriptor::real("rangeMin")
                 .description("The sample at the low end of the grey levels, a smaller one counting as it; given "
                              "together with rangeMax; absent: each object's smallest sample"),
             ParameterDescriptor::real("rangeMax")
                 .description("The sample at the high end of the grey levels, a larger one counting as it, above "
                              "rangeMin; given together with rangeMin; absent: each object's largest sample"),
             ParameterDescriptor::text("distancesPx")
                 .defaultText(kDefaultDistances)
                 .unit("px")
                 .description("The offset distances of Haralick: one to eight increasing integers from 1 to 64, "
                              "separated by commas, without spaces"),
             ParameterDescriptor::integer("windowPx")
                 .defaultInt(5)
                 .minimum(kMinimumWindowPx)
                 .maximum(kMaximumWindowPx)
                 .unit("px")
                 .description("The side of the square window of LocalStdDev, odd; only windows wholly inside the "
                              "object count"),
             ParameterDescriptor::integer("maximumObjectSizePx")
                 .defaultInt(256)
                 .minimum(1)
                 .maximum(kMaximumSizePx)
                 .unit("px")
                 .description("Choose it at least the largest object's extent. A larger object seen to reach its "
                              "tile's halo side is skipped and counted truncated; an object with parts farther apart "
                              "than it, or whose halo-side pixels lie under a smaller id, is measured over the "
                              "visible pixels within the halo and not counted truncated"),
             ParameterDescriptor::text("prefix").defaultText("").description(
                 "Put before every measurement name, followed by a dot unless it ends in one; empty: none")}},
        &measureTextureFromParameters, makeMeasureTexture(MeasureTextureParameters().objects("objects")),
        "Analytic: per-object double reference over the pixels the anchor raster assigns; Haralick et al. 1973, "
        "Ojala et al. 2002",
        "O(n * offsets) in the halo pixels for the pairs, O(n) for the windows and patterns, plus "
        "O(k * distances * levels^2) in the objects owned");
}

} // namespace detail

} // namespace slideio::processor
