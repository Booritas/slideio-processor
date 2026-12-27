// Requirements: UR-PIX-5, UR-PIX-11, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#pragma once

#include <slideio/processor/algorithm/pixel/threshold.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/raster_mask.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/reduction.hpp>

#include "bag.hpp"
#include "sample_codec.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace slideio::processor::detail {

/// The optional histogram range of a histogram-threshold operation: the
/// parameters 'histogramMinimum', 'histogramMaximum' and 'binCount'. Not given,
/// 8- and 16-bit integer types are binned one bin per value.
struct HistogramRange {
    bool given = false;
    double minimum = 0.0;
    double maximum = 0.0;
    int64_t binCount = 256;
};

/// The bounds of 'binCount'.
inline constexpr int64_t kMinimumBinCount = 2;
inline constexpr int64_t kMaximumBinCount = 1048576;

/// The spellings of ThresholdDirection in a parameter bag, indexed by the
/// enumerator.
inline constexpr const char* const kThresholdDirectionSpellings[2] = {"Above", "Below"};

/// Reads the three range keys. Refuses a range given by halves, or a binCount
/// without a range, by naming the key. Call it before bag.finish().
HistogramRange readHistogramRange(BagReader& bag, const OperationParameters& parameters);

/// Throws InvalidArgumentError "<operationName>: parameter ..." when a given
/// range is not finite, not ascending or too wide, or its binCount is out of
/// bounds. A range not given is valid.
void requireValidHistogramRange(const HistogramRange& range, const char* operationName);

/// Otsu's rule over bin counts: the smallest k maximising w0*w1*(m0-m1)^2, else
/// the highest non-empty bin. Call it only when the total count is above 0.
int64_t otsuThresholdBin(const std::vector<int64_t>& counts);

/// The multi-class Otsu objective of one class: weightedSum^2 / count, with
/// count the class's sample count and weightedSum the sum of bin index times
/// count over its bins, both taken as differences of ascending prefix sums.
/// The search and the tests' brute force both score a class through it.
double multiOtsuClassScore(double count, double weightedSum);

/// The multi-class Otsu threshold bin. The bins split into @p classes (2 to 5)
/// contiguous non-empty classes, numbered from one, by boundaries
/// b_1 < ... < b_{classes-1} (b_j is the first bin of class j + 1), maximising
/// score(class 1) + (score(class 2) + (... + score(class K))), each class
/// scored by multiOtsuClassScore. Ties are broken per suffix: at each step the
/// search keeps the smallest boundary among those whose score of the remaining
/// classes is exactly the largest. The result is k* = b_cut - 1, the last bin
/// before boundary @p cut (1 to @p classes - 1), the last bin of class @p cut;
/// classes 1 to @p cut are the Below side. @p classes 2 is otsuThresholdBin().
/// The search runs over the occupied bins, from the first non-empty to the
/// last: above 1024 of them, on groups of ceil(occupied / 1024) consecutive
/// bins counted from the first non-empty bin, so a boundary falls only at the
/// end of such a group; the histogram's size and its empty ends do not matter.
/// With fewer non-empty groups than classes it uses as many classes as there
/// are non-empty groups: two are otsuThresholdBin() over the bins, and when
/// @p cut then exceeds the boundaries it has, the result is the highest
/// non-empty bin. Call it only when the total count is above 0.
int64_t multiOtsuThresholdBin(const std::vector<int64_t>& counts, int32_t classes, int32_t cut);

/// The bytes multiOtsuThresholdBin() allocates at most.
int64_t multiOtsuScratchBytes();

/// The budget of one entry a subclass adds to the parameter bag beyond those
/// the base's accumulatedStateBytes() counts: a map node holding a key and a
/// value (112 bytes measured under MSVC), budgeted as the base budgets an
/// entry. A subclass's finaliseScratchBytes() adds it per key it sets.
inline constexpr int64_t kBagEntryBytes = 256;

/// The count target of the percentile rule over @p total counted samples,
/// min(total, max(1, ceil(m * total / 1e8))) for m = round(percentile * 1e6),
/// exact in integers at every total; percentiles finer than 1e-6 percent are
/// rounded. Call it with @p total above 0 and a finite percentile in [0, 100].
int64_t percentileTarget(double percentile, int64_t total);

/// How one channel's samples map to bins.
struct BinShape {
    // One bin per value of an 8- or 16-bit integer type: the bin is the integer
    // offset v - typeMinimum, never computed through a double.
    bool perValue = false;
    int64_t typeMinimum = 0;
    // The Histogram64 bounds. Per value, maxValue is typeMinimum + binCount, a
    // value the type cannot hold, so Histogram64's floor((v - min) / (max - min)
    // * binCount) divides and multiplies by the same power of two and is exactly
    // the integer offset.
    int32_t binCount = 0;
    double minValue = 0.0;
    double maxValue = 0.0;

    bool operator==(const BinShape& o) const {
        return perValue == o.perValue && typeMinimum == o.typeMinimum && binCount == o.binCount &&
               minValue == o.minValue && maxValue == o.maxValue;
    }
};

/// The bins a plane of @p type is counted in: @p range when it is given,
/// otherwise one bin per value of an 8- or 16-bit integer type. Any other type
/// without a range throws InvalidArgumentError, prefixed by @p operationName
/// and naming 'histogramMinimum' and 'histogramMaximum'.
BinShape binShapeFor(DataType type, const HistogramRange& range, const char* operationName);

/// Feeds @p reduction the samples of one plane of @p in that lie in @p tile,
/// not its halo, and that @p mask admits (all of them when it is null), as one
/// single-plane view; nothing when there are none. @p haloRect is the rect
/// @p in covers. Allocates one buffer of the plane's sample size per tile pixel.
void accumulateAdmitted(const BlockView& in, int32_t plane, const Rect64& tile, const Rect64& haloRect,
                        const RasterMask* mask, Reduction& reduction);

/// One source channel's histogram and, once finalised, its threshold bin.
struct ChannelState {
    DataType type = DataType::Byte;
    BinShape shape;
    std::unique_ptr<Histogram64> histogram;
    bool counted = false;
    int64_t thresholdBin = 0;
    // The operation's tile number when this channel was last accumulated; 0
    // before it ever is (tile numbers start at 1).
    int64_t countedInTile = 0;
};

/// A two-pass global threshold: pass one counts one histogram per source
/// channel, finalisation picks each channel's threshold bin through
/// thresholdBin(), pass two writes 255 for samples on the Above (bin above the
/// threshold bin) or Below (bin at or below it) side and 0 elsewhere.
class HistogramThresholdOperation : public Operation {
public:
    /// @p name is the operation's registered name, prefixing every message.
    /// Throws InvalidArgumentError for a direction or range it refuses.
    HistogramThresholdOperation(const char* name, ThresholdDirection direction, const HistogramRange& range);

    const char* name() const override { return name_; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    bool needsGlobalContext() const override { return true; }
    int64_t workingSetBytesPerLevelPixel() const override;
    int64_t workingSetBytesPerTile() const override;
    int64_t accumulatedStateBytes(int32_t planeCount) const override;

    void accumulate(const OperationContext& context) override;
    void combine(const Operation& other) override;
    void finalizeAccumulation() override;
    void apply(OperationContext& context) override;

protected:
    /// The threshold bin of a channel whose total count is above 0.
    virtual int64_t thresholdBin(const std::vector<int64_t>& counts) const = 0;

    /// The subclass's own data members beyond the base's (sizeof the base is
    /// counted already), kBagEntryBytes per parameter-bag key it adds, plus any
    /// scratch thresholdBin() allocates beyond its counts; added to
    /// accumulatedStateBytes().
    virtual int64_t finaliseScratchBytes() const { return 0; }

    /// Throws InvalidArgumentError prefixed by the operation's name.
    [[noreturn]] void fail(const std::string& problem) const;

    /// The parameters the operation replays; a derived class adds its own keys.
    OperationParameters parameters_;

private:
    static bool sameRect(const Rect64& a, const Rect64& b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }

    [[noreturn]] void failRepeatedChannel(int32_t channel) const;
    void requireDistinctChannels(const BlockView& in) const;
    ChannelState& stateFor(int32_t channel, DataType type);
    void finalizeChannel(ChannelState& state) const;
    bool isForeground(const ChannelState& state, const Sample& sample) const;

    const char* name_;
    ThresholdDirection direction_;
    bool hasRange_;
    double minimum_;
    double maximum_;
    int32_t binCount_ = 0;
    std::map<int32_t, ChannelState> channels_;
    // The tile rect being accumulated, and a number that changes whenever the
    // rect does; a channel counted for this rect holds the same number.
    Rect64 countedTile_{0, 0, -1, -1};
    int64_t tileSerial_ = 0;
};

} // namespace slideio::processor::detail
