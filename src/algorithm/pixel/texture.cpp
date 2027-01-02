// Requirements: UR-SEG-20, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/pixel/texture.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/sample_codec.hpp"
#include "detail/separable.hpp"
#include "detail/texture_kernels.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kDefaultFeatures =
    "haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,"
    "localStdDev";
constexpr const char* kDefaultDistances = "1";
constexpr int32_t kDefaultLevels = 8;
constexpr int32_t kDefaultWindowPx = 15;

} // namespace

namespace detail {

// The values PixelTextureParameters holds.
struct PixelTextureValues {
    std::string features = kDefaultFeatures;
    int32_t levels = kDefaultLevels;
    std::optional<double> rangeMin; // both or neither
    std::optional<double> rangeMax;
    std::string distancesPx = kDefaultDistances;
    int32_t windowPx = kDefaultWindowPx;
};

struct PixelTextureParametersAccess {
    // Null for moved-from parameters.
    static const PixelTextureValues* values(const PixelTextureParameters& parameters) noexcept;
};

} // namespace detail

class PixelTextureParameters::Impl : public detail::PixelTextureValues {};

namespace detail {

const PixelTextureValues* PixelTextureParametersAccess::values(const PixelTextureParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

namespace tk = detail::texture;

constexpr const char* kName = "pixel.texture";
constexpr int32_t kMinimumLevels = 2;
constexpr int32_t kMaximumLevels = 64;
constexpr int32_t kMinimumWindowPx = 3;
constexpr int32_t kMaximumWindowPx = 63;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// The pattern bin of a pixel that has no local binary pattern; above every bin.
constexpr uint8_t kNoPattern = 255;

// What one apply() call allocates beyond its blocks. Per pixel of the halo rect,
// the grey level and the pattern bin, a byte each. The rest covers the window's
// columns: 24 bytes for each of windowPx columns, where the halo rect has at
// least windowPx^2 pixels. In a window of 3 over a tile of one pixel those are
// 18 bytes more than the 72 declared per pixel; kBytesPerTile covers them.
constexpr int64_t kBytesPerPixel = 8;
// What does not scale with the tile, as an upper bound: per distance, a double
// for each cell of the four co-occurrence matrices, which covers their 32-bit
// counts and the one matrix of probabilities, and for each of the thirteen
// statistics in the four directions; the histograms of the levels and of the
// pattern bins; and, in kBytesPerTile and the slack of the matrices, the
// StatisticsScratch of about 32 bytes per level and the allocator's overhead.
constexpr int64_t kBytesPerDistanceAndSquaredLevel = static_cast<int64_t>(tk::kDirections.size() * sizeof(double));
constexpr int64_t kBytesPerDistance =
    static_cast<int64_t>(tk::kDirections.size() * tk::kStatisticNames.size() * sizeof(double));
constexpr int64_t kBytesPerBin = 8;
constexpr int64_t kBytesPerTile = 1024;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void failParameter(const char* key, const std::string& problem) {
    fail(std::string("parameter '") + key + "' " + problem);
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

enum class Family : int32_t { Haralick, LocalBinaryPatterns, Entropy, LocalStdDev };

// What one output plane holds.
struct PlaneSpec {
    Family family;
    size_t distance; // of Haralick, the index in the distances
    size_t item;     // of Haralick, the index in tk::kStatisticNames; of LocalBinaryPatterns, the bin
};

// The figures `features` names.
struct Selection {
    std::array<bool, tk::kStatisticNames.size()> haralick{};
    std::array<bool, tk::kPatternBins> lbp{};
    bool entropy = false;
    bool localStdDev = false;
};

std::string withoutSpacesAround(const std::string& text) {
    const size_t first = text.find_first_not_of(' ');
    return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(' ') - first + 1);
}

// Selects the figures of one word; false when it is unknown.
bool selectWord(const std::string& word, Selection& selection) {
    const auto select = [&word](bool& figure) {
        if (figure) {
            failParameter("features", "selects a plane twice with '" + word + "'");
        }
        figure = true;
    };
    if (word == "entropy") {
        select(selection.entropy);
        return true;
    }
    if (word == "localStdDev") {
        select(selection.localStdDev);
        return true;
    }
    bool known = false;
    for (size_t s = 0; s < selection.haralick.size(); ++s) {
        if (word == "haralick" || word == std::string("haralick.") + tk::kStatisticNames[s]) {
            select(selection.haralick[s]);
            known = true;
        }
    }
    for (size_t bin = 0; bin < selection.lbp.size(); ++bin) {
        if (word == "lbp" || word == "lbp." + std::to_string(bin)) {
            select(selection.lbp[bin]);
            known = true;
        }
    }
    return known;
}

Selection parseFeatures(const std::string& list) {
    if (list.empty()) {
        failParameter("features", "must not be empty");
    }
    Selection selection;
    for (const std::string& item : tk::splitList(list)) {
        const std::string word = withoutSpacesAround(item);
        if (!selectWord(word, selection)) {
            failParameter("features", "names an unknown feature '" + word + "'");
        }
    }
    return selection;
}

// The output planes in their canonical order.
std::vector<PlaneSpec> planPlanes(const Selection& selection, size_t distances) {
    std::vector<PlaneSpec> planes;
    for (size_t d = 0; d < distances; ++d) {
        for (size_t s = 0; s < selection.haralick.size(); ++s) {
            if (selection.haralick[s]) {
                planes.push_back(PlaneSpec{Family::Haralick, d, s});
            }
        }
    }
    for (size_t bin = 0; bin < selection.lbp.size(); ++bin) {
        if (selection.lbp[bin]) {
            planes.push_back(PlaneSpec{Family::LocalBinaryPatterns, 0, bin});
        }
    }
    if (selection.entropy) {
        planes.push_back(PlaneSpec{Family::Entropy, 0, 0});
    }
    if (selection.localStdDev) {
        planes.push_back(PlaneSpec{Family::LocalStdDev, 0, 0});
    }
    return planes;
}

// The samples the grey levels span.
struct SampleRange {
    double lo;
    double hi;
};

template <typename T>
SampleRange rangeOf() {
    return {static_cast<double>(std::numeric_limits<T>::min()), static_cast<double>(std::numeric_limits<T>::max())};
}

// The range of an integer type; none for the others.
std::optional<SampleRange> rangeOfType(DataType type) {
    switch (type) {
    case DataType::Byte:
        return rangeOf<uint8_t>();
    case DataType::Int8:
        return rangeOf<int8_t>();
    case DataType::UInt16:
        return rangeOf<uint16_t>();
    case DataType::Int16:
        return rangeOf<int16_t>();
    case DataType::UInt32:
        return rangeOf<uint32_t>();
    case DataType::Int32:
        return rangeOf<int32_t>();
    default:
        return std::nullopt;
    }
}

// The input of one tile, made ready for its windows. Positions are relative to
// the halo rect.
struct PreparedBlock {
    const BlockView& input;
    int64_t width;
    // Row-major over the halo rect: each pixel's grey level, tk::kNoLevel where
    // it holds NaN or lies beyond the level. Such a pixel is in no window, which
    // is what clips the windows to the level.
    std::vector<uint8_t> levels;
    // Laid out as the levels: the bin of each pixel's local binary pattern,
    // kNoPattern where the pixel or one of its eight neighbours has no level.
    // Empty when no plane needs it.
    std::vector<uint8_t> patternBins;

    uint8_t levelAt(int64_t x, int64_t y) const { return levels[static_cast<size_t>(y * width + x)]; }
    uint8_t patternBinAt(int64_t x, int64_t y) const { return patternBins[static_cast<size_t>(y * width + x)]; }
    double sampleAt(int64_t x, int64_t y) const {
        const auto* row = static_cast<const uint8_t*>(input.planeData(0)) + y * input.planeRowStrideBytes(0);
        return detail::sampleAsDouble(detail::readSample(row, x, input.planeType(0)));
    }
};

// The mean and the squared deviations of a set of samples: of one column of the
// window, or of several merged. They come from those samples alone, so no other
// sample of the tile can change them or their rounding.
struct WindowColumn {
    double mean = 0.0;
    double squares = 0.0; // the sum of the squared deviations from the mean
    int32_t samples = 0;  // the finite ones
    int32_t infinite = 0; // left out of the mean and the squares

    // Takes in one sample, not NaN (Welford's update).
    void add(double v) {
        if (std::isinf(v)) {
            ++infinite;
            return;
        }
        ++samples;
        const double delta = v - mean;
        mean += delta / samples;
        squares += delta * (v - mean);
    }

    // Takes in the samples of @p other.
    void merge(const WindowColumn& other) {
        infinite += other.infinite;
        if (other.samples == 0) {
            return;
        }
        const double before = samples;
        const double added = other.samples;
        samples += other.samples;
        const double delta = other.mean - mean;
        mean += delta * (added / samples);
        squares += other.squares;
        // The first samples bring their own squares only. Their mean squared can
        // overflow, which would make the product with 0 NaN.
        if (before > 0.0) {
            squares += delta * delta * (before * added / samples);
        }
    }
};

// What the window holds as it slides along one output row, by entering and
// leaving one column at a time.
struct WindowState {
    std::vector<int32_t> histogram; // samples by grey level
    int32_t samples = 0;
    // The window's columns, each in the slot of its position modulo the window's
    // side. Merged afresh at every pixel: subtracting a column that has left
    // would leave its rounding behind.
    std::vector<WindowColumn> columns;
    // The slot of the window's leftmost column. The merge starts there, since its
    // rounding depends on the order and the slots depend on the tile.
    size_t leftmost = 0;
    // Of each distance and, within it, each of tk::kDirections: the symmetric
    // co-occurrence matrix, levels x levels and row-major, of the pixel pairs in
    // the window, and the number of those pairs, each of which is two entries.
    // Counts, so the sliding leaves no rounding behind.
    std::vector<int32_t> matrices;
    std::vector<int32_t> pairs;
    // Pixels by the bin of their local binary pattern, and their number: of the
    // window's centres, the pixels whose eight neighbours are in it too.
    std::array<int32_t, tk::kPatternBins> patterns{};
    int32_t centres = 0;
};

// What the haralick planes of one pixel are computed in, reused from pixel to
// pixel.
struct HaralickScratch {
    std::vector<double> probabilities; // one matrix
    tk::StatisticsScratch statistics;
    std::vector<tk::Statistics> figures; // by distance, the means over the directions
};

class PixelTextureOperation : public Operation {
public:
    PixelTextureOperation(const detail::PixelTextureValues& p, const Selection& selection,
                          std::vector<int32_t> distances)
        : planes_(planPlanes(selection, distances.size())),
          haralick_(std::find(selection.haralick.begin(), selection.haralick.end(), true) !=
                    selection.haralick.end()),
          lbp_(std::find(selection.lbp.begin(), selection.lbp.end(), true) != selection.lbp.end()),
          localStdDev_(selection.localStdDev),
          levels_(p.levels),
          distances_(std::move(distances)),
          window_(p.windowPx) {
        parameters_.setString("features", p.features.c_str())
            .setInt("levels", p.levels)
            .setString("distancesPx", p.distancesPx.c_str())
            .setInt("windowPx", p.windowPx);
        if (p.rangeMin && p.rangeMax) {
            range_ = SampleRange{*p.rangeMin, *p.rangeMax};
            parameters_.setDouble("rangeMin", *p.rangeMin).setDouble("rangeMax", *p.rangeMax);
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    // The float types need a range, but the catalog holds every instance to one
    // set, whatever its parameters: levelRange() refuses them without.
    DataTypeSet supportedTypes() const override { return detail::floatFilterTypes(); }
    Halo halo() const override { return Halo::uniform(window_ / 2); }
    DataType outputType(DataType input) const override { return detail::floatFilterOutputType(input); }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return false; }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        if (inputPlaneCount != 1) {
            fail("takes one input plane, got " + std::to_string(inputPlaneCount));
        }
        return static_cast<int32_t>(planes_.size());
    }
    int64_t workingSetBytesPerLevelPixel() const override { return kBytesPerPixel; }
    int64_t workingSetBytesPerTile() const override {
        const auto distances = static_cast<int64_t>(distances_.size());
        return kBytesPerDistanceAndSquaredLevel * distances * levels_ * levels_ + kBytesPerDistance * distances +
               kBytesPerBin * (levels_ + static_cast<int64_t>(tk::kPatternBins)) + kBytesPerTile;
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        checkBlocks(in, out, tile, halo);

        const PreparedBlock block = prepare(in, halo, context.levelRectAtLevel());
        WindowState window;
        HaralickScratch haralick;
        // The first window's top-left pixel in the block.
        const int64_t left = tile.x - halo.x - window_ / 2;
        const int64_t top = tile.y - halo.y - window_ / 2;
        for (int64_t y = 0; y < tile.height; ++y) {
            clear(window);
            for (int64_t x = left; x < left + window_ - 1; ++x) {
                enterColumn(block, x, left, top + y, window);
            }
            for (int64_t x = 0; x < tile.width; ++x) {
                enterColumn(block, left + x + window_ - 1, left + x, top + y, window);
                if (haralick_) {
                    computeHaralick(window, haralick);
                }
                writePixel(window, haralick, x, y, out);
                leaveColumn(block, left + x, top + y, window);
            }
        }
    }

private:
    void checkBlocks(const BlockView& in, const BlockView& out, const Rect64& tile, const Rect64& halo) const {
        if (in.planeCount() != 1) {
            internal("the input has " + std::to_string(in.planeCount()) + " planes, not 1");
        }
        const int64_t radius = window_ / 2;
        const Rect64 reached{tile.x - radius, tile.y - radius, tile.width + 2 * radius, tile.height + 2 * radius};
        if (in.width() != halo.width || in.height() != halo.height || !(halo.intersected(reached) == reached)) {
            internal("the input does not cover the tile grown by half the window");
        }
        if (static_cast<size_t>(out.planeCount()) != planes_.size()) {
            internal("the output has " + std::to_string(out.planeCount()) + " planes, not " +
                     std::to_string(planes_.size()));
        }
        if (out.width() != tile.width || out.height() != tile.height) {
            internal("the output does not match the tile");
        }
        for (int32_t plane = 0; plane < out.planeCount(); ++plane) {
            if (out.planeType(plane) != outputType(in.planeType(0))) {
                internal("output plane " + std::to_string(plane) + " has the wrong type");
            }
        }
    }

    // The samples the grey levels of a @p type plane span.
    SampleRange levelRange(DataType type) const {
        if (!supportedTypes().contains(type)) {
            throw UnsupportedDataTypeError(
                (std::string(kName) + ": " + dataTypeName(type) + " input is not supported").c_str(), type,
                supportedTypes());
        }
        if (range_) {
            return *range_;
        }
        const std::optional<SampleRange> ofType = rangeOfType(type);
        if (!ofType) {
            throw UnsupportedDataTypeError((std::string(kName) + ": " + dataTypeName(type) +
                                            " input needs the parameters 'rangeMin' and 'rangeMax'")
                                               .c_str(),
                                           type, supportedTypes().intersect(DataTypeSet::integerTypes()));
        }
        return *ofType;
    }

    PreparedBlock prepare(const BlockView& in, const Rect64& halo, const Rect64& level) const {
        const SampleRange range = levelRange(in.planeType(0));
        PreparedBlock block{in, halo.width, {}, {}};
        block.levels.assign(static_cast<size_t>(halo.width * halo.height), tk::kNoLevel);
        // The level is unknown, and empty, in a context built without a run.
        const Rect64 visible = level.isEmpty() ? halo : halo.intersected(level);
        // Halved when the span of the range is more than a double can hold.
        const double scale = std::isfinite(range.hi - range.lo) ? 1.0 : 0.5;
        const double span = range.hi * scale - range.lo * scale;
        for (int64_t y = visible.y - halo.y; y < visible.bottom() - halo.y; ++y) {
            for (int64_t x = visible.x - halo.x; x < visible.right() - halo.x; ++x) {
                const double v = block.sampleAt(x, y);
                if (std::isnan(v)) {
                    continue;
                }
                block.levels[static_cast<size_t>(y * block.width + x)] =
                    tk::levelOf(v * scale, range.lo * scale, span, levels_);
            }
        }
        if (lbp_) {
            findPatterns(block, halo.height);
        }
        return block;
    }

    // Sets the pattern bins of @p block, of @p height rows, from its levels and
    // samples. The block's outermost pixels keep kNoPattern: no window has them
    // as a centre.
    static void findPatterns(PreparedBlock& block, int64_t height) {
        block.patternBins.assign(block.levels.size(), kNoPattern);
        for (int64_t y = 1; y < height - 1; ++y) {
            for (int64_t x = 1; x < block.width - 1; ++x) {
                const auto isSample = [&block, x, y](const tk::Direction& to) {
                    return block.levelAt(x + to.dx, y + to.dy) != tk::kNoLevel;
                };
                if (block.levelAt(x, y) == tk::kNoLevel ||
                    !std::all_of(tk::kNeighbours.begin(), tk::kNeighbours.end(), isSample)) {
                    continue;
                }
                const double centre = block.sampleAt(x, y);
                uint32_t pattern = 0;
                for (size_t bit = 0; bit < tk::kNeighbours.size(); ++bit) {
                    const tk::Direction& to = tk::kNeighbours[bit];
                    if (block.sampleAt(x + to.dx, y + to.dy) >= centre) {
                        pattern |= 1u << bit;
                    }
                }
                block.patternBins[static_cast<size_t>(y * block.width + x)] = tk::kBinOfPattern[pattern];
            }
        }
    }

    void clear(WindowState& window) const {
        window.histogram.assign(static_cast<size_t>(levels_), 0);
        window.samples = 0;
        if (localStdDev_) {
            window.columns.assign(static_cast<size_t>(window_), WindowColumn());
        }
        if (haralick_) {
            const size_t offsets = distances_.size() * tk::kDirections.size();
            window.matrices.assign(offsets * cells(), 0);
            window.pairs.assign(offsets, 0);
        }
        window.patterns.fill(0);
        window.centres = 0;
    }

    // The cells of one co-occurrence matrix.
    size_t cells() const { return static_cast<size_t>(levels_) * static_cast<size_t>(levels_); }

    // Adds @p count, 1 or -1, to the matrices for every pixel pair that has an
    // end in the block's column @p x and the other in the window, whose columns
    // are @p first to @p last, x among them, and whose top row is @p top.
    void countPairsOfColumn(const PreparedBlock& block, int64_t x, int64_t first, int64_t last, int64_t top,
                            int32_t count, WindowState& window) const {
        for (size_t d = 0; d < distances_.size(); ++d) {
            for (size_t k = 0; k < tk::kDirections.size(); ++k) {
                const int64_t dx = int64_t{distances_[d]} * tk::kDirections[k].dx;
                const int64_t dy = int64_t{distances_[d]} * tk::kDirections[k].dy;
                const size_t offset = d * tk::kDirections.size() + k;
                countPairsAtOffset(block, x, dx, dy, first, last, top, count, offset, window);
                // The column holds both ends of a vertical pair, which the offset
                // has found from its upper end.
                if (dx != 0) {
                    countPairsAtOffset(block, x, -dx, -dy, first, last, top, count, offset, window);
                }
            }
        }
    }

    // Of those pairs, the ones from a pixel (x, y) of the column to the pixel
    // (x + dx, y + dy), into the matrix @p offset.
    void countPairsAtOffset(const PreparedBlock& block, int64_t x, int64_t dx, int64_t dy, int64_t first, int64_t last,
                            int64_t top, int32_t count, size_t offset, WindowState& window) const {
        if (x + dx < first || x + dx > last) {
            return;
        }
        int32_t* matrix = window.matrices.data() + offset * cells();
        const auto levels = static_cast<size_t>(levels_);
        // The rows from which y + dy is a row of the window too.
        const int64_t begin = top + std::max<int64_t>(0, -dy);
        const int64_t end = top + window_ - std::max<int64_t>(0, dy);
        for (int64_t y = begin; y < end; ++y) {
            const uint8_t a = block.levelAt(x, y);
            const uint8_t b = block.levelAt(x + dx, y + dy);
            if (a == tk::kNoLevel || b == tk::kNoLevel) {
                continue;
            }
            matrix[a * levels + b] += count;
            matrix[b * levels + a] += count;
            window.pairs[offset] += count;
        }
    }

    // Adds @p count, 1 or -1, to the patterns for every centre in the block's
    // column @p x, which is neither the first nor the last of the window whose
    // top row is @p top. The top and the bottom row hold no centre either. Where
    // the level clips the window, the pixels along the clipped side have no
    // pattern, so they are no centres.
    void countCentresOfColumn(const PreparedBlock& block, int64_t x, int64_t top, int32_t count,
                              WindowState& window) const {
        for (int64_t y = top + 1; y < top + window_ - 1; ++y) {
            const uint8_t bin = block.patternBinAt(x, y);
            if (bin != kNoPattern) {
                window.patterns[bin] += count;
                window.centres += count;
            }
        }
    }

    // Takes in the block's column @p x, from the window's top row @p top down.
    // The window already holds the columns from @p first to the one before x.
    void enterColumn(const PreparedBlock& block, int64_t x, int64_t first, int64_t top, WindowState& window) const {
        WindowColumn column;
        for (int64_t y = top; y < top + window_; ++y) {
            const uint8_t level = block.levelAt(x, y);
            if (level == tk::kNoLevel) {
                continue;
            }
            ++window.histogram[level];
            ++window.samples;
            if (localStdDev_) {
                column.add(block.sampleAt(x, y));
            }
        }
        if (localStdDev_) {
            window.columns[static_cast<size_t>(x % window_)] = column;
            window.leftmost = static_cast<size_t>(first % window_);
        }
        if (haralick_) {
            countPairsOfColumn(block, x, first, x, top, 1, window);
        }
        // The column before x now has its right neighbours in the window.
        if (lbp_ && x - 1 > first) {
            countCentresOfColumn(block, x - 1, top, 1, window);
        }
    }

    // Takes out the column @p x that enterColumn() took in, the first of a whole
    // window. The next column to enter takes its slot in the columns.
    void leaveColumn(const PreparedBlock& block, int64_t x, int64_t top, WindowState& window) const {
        for (int64_t y = top; y < top + window_; ++y) {
            const uint8_t level = block.levelAt(x, y);
            if (level != tk::kNoLevel) {
                --window.histogram[level];
                --window.samples;
            }
        }
        if (haralick_) {
            countPairsOfColumn(block, x, x, x + window_ - 1, top, -1, window);
        }
        // The column after x loses its left neighbours.
        if (lbp_) {
            countCentresOfColumn(block, x + 1, top, -1, window);
        }
    }

    // Sets the figures of @p scratch: at each distance, of each statistic, the
    // mean over the directions where it is finite; NaN where it is in none.
    void computeHaralick(const WindowState& window, HaralickScratch& scratch) const {
        scratch.probabilities.resize(cells());
        scratch.figures.resize(distances_.size());
        for (size_t d = 0; d < distances_.size(); ++d) {
            tk::Statistics totals{};
            std::array<int32_t, tk::kStatisticNames.size()> directions{};
            for (size_t k = 0; k < tk::kDirections.size(); ++k) {
                const size_t offset = d * tk::kDirections.size() + k;
                if (window.pairs[offset] == 0) {
                    continue;
                }
                const double entries = 2.0 * window.pairs[offset];
                const int32_t* matrix = window.matrices.data() + offset * cells();
                std::transform(matrix, matrix + cells(), scratch.probabilities.begin(),
                               [entries](int32_t cell) { return cell / entries; });
                const tk::Statistics statistics =
                    tk::statisticsOf(scratch.probabilities.data(), levels_, scratch.statistics);
                for (size_t s = 0; s < statistics.size(); ++s) {
                    if (std::isfinite(statistics[s])) {
                        totals[s] += statistics[s];
                        ++directions[s];
                    }
                }
            }
            for (size_t s = 0; s < totals.size(); ++s) {
                scratch.figures[d][s] = directions[s] > 0 ? totals[s] / directions[s] : kNaN;
            }
        }
    }

    // Writes the figures of @p window, those of the haralick planes computed in
    // @p haralick, to the pixel (x, y) of every output plane.
    void writePixel(const WindowState& window, const HaralickScratch& haralick, int64_t x, int64_t y,
                    BlockView& out) const {
        for (size_t p = 0; p < planes_.size(); ++p) {
            const auto plane = static_cast<int32_t>(p);
            auto* row = static_cast<uint8_t*>(out.planeData(plane)) + y * out.planeRowStrideBytes(plane);
            bool overflowed = false; // a float type saturates
            const double figure = figureOf(planes_[p], window, haralick);
            detail::writeSample(row, x, out.planeType(plane),
                                detail::Sample{detail::Sample::Kind::Float, 0, 0, figure},
                                RoundingMode::Nearest, OverflowMode::Saturate, overflowed);
        }
    }

    static double figureOf(const PlaneSpec& plane, const WindowState& window, const HaralickScratch& haralick) {
        if (window.samples == 0) {
            return kNaN;
        }
        switch (plane.family) {
        case Family::Entropy:
            return entropyOf(window);
        case Family::LocalStdDev:
            return localStdDevOf(window);
        case Family::Haralick:
            return haralick.figures[plane.distance][plane.item];
        case Family::LocalBinaryPatterns:
            return window.centres > 0 ? static_cast<double>(window.patterns[plane.item]) / window.centres : kNaN;
        }
        return kNaN;
    }

    // The Shannon entropy of the grey levels, in bits.
    static double entropyOf(const WindowState& window) {
        double entropy = 0.0;
        for (const int32_t count : window.histogram) {
            entropy += tk::entropyTerm(static_cast<double>(count) / window.samples);
        }
        return entropy;
    }

    // The population standard deviation of the samples; NaN when one is infinite
    // or the sums overflow.
    static double localStdDevOf(const WindowState& window) {
        WindowColumn total;
        for (size_t i = 0; i < window.columns.size(); ++i) {
            total.merge(window.columns[(window.leftmost + i) % window.columns.size()]);
        }
        if (total.infinite > 0 || total.samples == 0) {
            return kNaN;
        }
        const double variance = total.squares / total.samples;
        return std::isfinite(variance) ? std::sqrt(variance) : kNaN;
    }

    std::vector<PlaneSpec> planes_;
    bool haralick_;    // whether a plane needs the co-occurrence matrices
    bool lbp_;         // whether a plane needs the pattern bins
    bool localStdDev_; // whether a plane needs the window's columns
    int32_t levels_;
    std::optional<SampleRange> range_; // none: the input type's
    std::vector<int32_t> distances_;
    int32_t window_;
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
OperationPtr makeFrom(const detail::PixelTextureValues& p) {
    const Selection selection = parseFeatures(p.features);
    if (p.levels < kMinimumLevels || p.levels > kMaximumLevels) {
        failParameter("levels", "must be between 2 and 64");
    }
    checkRange(p.rangeMin, p.rangeMax);
    if (p.windowPx < kMinimumWindowPx || p.windowPx > kMaximumWindowPx || p.windowPx % 2 == 0) {
        failParameter("windowPx", "must be odd and between 3 and 63");
    }
    std::vector<int32_t> distances = tk::parseDistances(p.distancesPx, kName);
    if (distances.back() >= p.windowPx) {
        failParameter("distancesPx", "must list distances below windowPx");
    }
    return std::make_shared<PixelTextureOperation>(p, selection, std::move(distances));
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

OperationPtr pixelTextureFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::PixelTextureValues p;
    p.features = bag.getString("features", kDefaultFeatures);
    p.levels = readInt32(bag, "levels", p.levels);
    p.rangeMin = readOptional(bag, "rangeMin");
    p.rangeMax = readOptional(bag, "rangeMax");
    p.distancesPx = bag.getString("distancesPx", kDefaultDistances);
    p.windowPx = readInt32(bag, "windowPx", p.windowPx);
    bag.finish();
    return makeFrom(p);
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("PixelTextureParameters: the parameters were moved from");
    }
}

void checkNotNull(const char* value, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError(
            (std::string("PixelTextureParameters: parameter '") + key + "' must not be null").c_str());
    }
}

} // namespace

PixelTextureParameters::PixelTextureParameters() : impl_(std::make_unique<Impl>()) {}

PixelTextureParameters::PixelTextureParameters(const PixelTextureParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

PixelTextureParameters::PixelTextureParameters(PixelTextureParameters&& other) noexcept = default;

PixelTextureParameters& PixelTextureParameters::operator=(const PixelTextureParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

PixelTextureParameters& PixelTextureParameters::operator=(PixelTextureParameters&& other) noexcept = default;

PixelTextureParameters::~PixelTextureParameters() = default;

PixelTextureParameters& PixelTextureParameters::features(const char* list) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(list, "features");
    impl_->features = list;
    return *this;
}

PixelTextureParameters& PixelTextureParameters::levels(int32_t levels) {
    checkNotMovedFrom(impl_.get());
    impl_->levels = levels;
    return *this;
}

PixelTextureParameters& PixelTextureParameters::range(double minimum, double maximum) {
    checkNotMovedFrom(impl_.get());
    impl_->rangeMin = minimum;
    impl_->rangeMax = maximum;
    return *this;
}

PixelTextureParameters& PixelTextureParameters::distancesPx(const char* list) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(list, "distancesPx");
    impl_->distancesPx = list;
    return *this;
}

PixelTextureParameters& PixelTextureParameters::windowPx(int32_t side) {
    checkNotMovedFrom(impl_.get());
    impl_->windowPx = side;
    return *this;
}

OperationPtr makePixelTexture(const PixelTextureParameters& parameters) {
    const detail::PixelTextureValues* p = detail::PixelTextureParametersAccess::values(parameters);
    if (p == nullptr) {
        failParameter("parameters", "was moved from");
    }
    return makeFrom(*p);
}

namespace detail {

OperationFactoryPtr makePixelTextureFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Turns one plane into planes of texture figures, each pixel's taken over the square window centred on it "
            "and clipped to the level. Whatever the order of features, the planes come in this one: for each distance "
            "ascending, the selected haralick statistics in the order angularSecondMoment, contrast, correlation, "
            "variance, inverseDifferenceMoment, sumAverage, sumVariance, sumEntropy, entropy, differenceVariance, "
            "differenceEntropy, informationMeasure1, informationMeasure2; then the selected lbp bins ascending; then "
            "entropy; then localStdDev. The default is six planes: haralick angularSecondMoment, contrast, "
            "inverseDifferenceMoment and entropy at distance 1, entropy and localStdDev. The grey levels span one "
            "fixed range for every window: rangeMin to rangeMax, or without them the input type's range; a float "
            "input needs rangeMin and rangeMax.",
            {ParameterDescriptor::text("features")
                 .defaultText(kDefaultFeatures)
                 .description("The output planes, as words separated by commas: haralick.<statistic> or haralick for "
                              "all thirteen, lbp.<bin> with a bin from 0 to 9 or lbp for all ten, entropy and "
                              "localStdDev; no plane may be selected twice"),
             ParameterDescriptor::integer("levels")
                 .defaultInt(kDefaultLevels)
                 .minimum(kMinimumLevels)
                 .maximum(kMaximumLevels)
                 .description("The number of grey levels the samples are quantised to for haralick and entropy"),
             ParameterDescriptor::real("rangeMin")
                 .description("The sample at the low end of the grey levels, a smaller one counting as it; given "
                              "together with rangeMax; absent: the smallest value of the input type, which must then "
                              "be an integer type"),
             ParameterDescriptor::real("rangeMax")
                 .description("The sample at the high end of the grey levels, a larger one counting as it, above "
                              "rangeMin; given together with rangeMin; absent: the largest value of the input type, "
                              "which must then be an integer type"),
             ParameterDescriptor::text("distancesPx")
                 .defaultText(kDefaultDistances)
                 .unit("px")
                 .description("The offset distances of haralick: one to eight increasing integers from 1 to 64, each "
                              "below windowPx, separated by commas, without spaces"),
             ParameterDescriptor::integer("windowPx")
                 .defaultInt(kDefaultWindowPx)
                 .minimum(kMinimumWindowPx)
                 .maximum(kMaximumWindowPx)
                 .unit("px")
                 .description("The side of the square window, odd")}},
        &pixelTextureFromParameters,
        "Brute force: every window gathered afresh per pixel, in double; equal to measure.texture on a square object of "
        "the window's side; Haralick et al. 1973, Ojala et al. 2002",
        "O(n * distances * (windowPx + levels^2)) in the halo'd pixels; the window side enters linearly");
}

} // namespace detail

} // namespace slideio::processor
