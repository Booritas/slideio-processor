// Requirements: UR-RES-22
// The statistics of one aggregate group, reduced from its values one at a time.
#pragma once

#include "storage/detail/aggregate_impl.hpp"

#include <slideio/processor/storage/aggregate_query.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace slideio::processor::detail {

// Reduces the rows of one group at a time. Values must arrive in ascending order.
class GroupAccumulator {
public:
    explicit GroupAccumulator(const AggregateQuery& query) {
        for (int32_t i = 0; i < query.percentileCount(); ++i) percentiles_.push_back(query.percentileAt(i));
        for (int32_t i = 0; i < query.histogramEdgeCount(); ++i) edges_.push_back(query.histogramEdgeAt(i));
        clear();
    }

    void clear() {
        count_ = measured_ = withArea_ = below_ = above_ = 0;
        sum_ = origin_ = mean_ = m2_ = areaSum_ = 0.0;
        min_ = max_ = kAggregateNaN;
        values_.clear();
        bins_.assign(edges_.empty() ? 0 : edges_.size() - 1, 0);
    }

    void addObject() { ++count_; }
    void addArea(double area) {
        ++withArea_;
        areaSum_ += area;
    }
    void addValue(double v) {
        if (std::isnan(v)) return;  // not measured
        min_ = measured_ == 0 ? v : std::min(min_, v);
        max_ = measured_ == 0 ? v : std::max(max_, v);
        ++measured_;
        sum_ += v;
        // Welford's update: the running mean and the sum of squared deviations from it, so
        // that a small spread around a large mean (integrated intensities) is not lost to
        // cancellation, as sumsq / n - mean^2 loses it. Taken from the first value as
        // origin: the values arrive sorted, so the rounding of the mean would all go one way.
        if (measured_ == 1) origin_ = v;
        const double shifted = v - origin_;
        const double delta = shifted - mean_;
        mean_ += delta / static_cast<double>(measured_);
        m2_ += delta * (shifted - mean_);
        if (!percentiles_.empty()) values_.push_back(v);
        if (!edges_.empty()) {
            const auto above = std::upper_bound(edges_.begin(), edges_.end(), v);
            if (above == edges_.begin()) {
                ++below_;
            } else if (above == edges_.end()) {
                ++above_;
            } else {
                ++bins_[static_cast<size_t>(above - edges_.begin()) - 1];
            }
        }
    }

    // Writes the figures into `group`, leaving its key alone. The group covers `areaPixels`
    // square pixels of `pixelSize` micrometres a side; NaN for either when unknown.
    void writeTo(AggregateGroup& group, double areaPixels, double pixelSize) const {
        auto& out = AggregateAccess::of(group);
        out.count = count_;
        out.measured = measured_;
        out.sum = sum_;
        if (measured_ > 0) {
            const double n = static_cast<double>(measured_);
            out.mean = sum_ / n;
            // Not finite for an infinite value or an overflow of the sum or of the squared
            // deviations; std::max would make a NaN 0.
            const double variance = m2_ / n;
            out.stdDev = std::isfinite(variance) && std::isfinite(out.mean) ? std::sqrt(std::max(0.0, variance))
                                                                           : kAggregateNaN;
            out.min = min_;
            out.max = max_;
        }
        for (const double p : percentiles_) out.percentiles.push_back(percentile(p));
        out.bins = bins_;
        out.below = below_;
        out.above = above_;
        out.areaSquareMicrometres = areaPixels * pixelSize * pixelSize;
        out.density = static_cast<double>(count_) / (out.areaSquareMicrometres / 1e6);
        // Objects without any area measurement cover an unknown share; no objects cover none.
        out.areaFraction = count_ > 0 && withArea_ == 0 ? kAggregateNaN : areaSum_ / areaPixels;
    }

private:
    // The nearest-rank percentile; p = 0 gives the minimum.
    double percentile(double p) const {
        if (values_.empty()) return kAggregateNaN;
        // Rounding, of p itself and of the two operations, can put a whole rank a few ulps
        // above itself, where ceil would take the next one.
        const double exact = p * static_cast<double>(values_.size()) / 100.0;
        const double nearest = std::round(exact);
        const bool whole = std::abs(exact - nearest) <= 4.0 * std::numeric_limits<double>::epsilon() * exact;
        const double rank = whole ? nearest : std::ceil(exact);
        const size_t index = rank < 1.0 ? 0 : static_cast<size_t>(rank) - 1;
        return values_[std::min(index, values_.size() - 1)];
    }

    std::vector<double> percentiles_;
    std::vector<double> edges_;
    int64_t count_ = 0;
    int64_t measured_ = 0;
    int64_t withArea_ = 0;  // objects with an area measurement
    double sum_ = 0.0;
    double origin_ = 0.0;  // the first value; Welford's figures are of the values less it
    double mean_ = 0.0;    // Welford's running mean of the shifted values so far
    double m2_ = 0.0;      // and their sum of squared deviations from it
    double min_ = kAggregateNaN;
    double max_ = kAggregateNaN;
    double areaSum_ = 0.0;  // of the producer's area measurements, in square pixels
    std::vector<double> values_;  // only when percentiles are asked for
    std::vector<int64_t> bins_;
    int64_t below_ = 0;
    int64_t above_ = 0;
};

} // namespace slideio::processor::detail
