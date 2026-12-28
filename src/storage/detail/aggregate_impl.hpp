// Requirements: UR-RES-22
// The private state of AggregateGroup and AggregateResult, which aggregate_query.cpp exposes
// through the public accessors and aggregate_reduce.cpp fills.
#pragma once

#include <slideio/processor/storage/aggregate_query.hpp>
#include <slideio/processor/storage/types.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace slideio::processor {

namespace detail {
inline constexpr double kAggregateNaN = std::numeric_limits<double>::quiet_NaN();
}

class AggregateGroup::Impl {
public:
    GroupBy kind = GroupBy::None;
    LabelId label;
    std::string labelName;
    ObjectId object;
    int64_t count = 0;
    int64_t measured = 0;
    double sum = 0.0;
    double mean = detail::kAggregateNaN;
    double stdDev = detail::kAggregateNaN;
    double min = detail::kAggregateNaN;
    double max = detail::kAggregateNaN;
    std::vector<double> percentiles;
    std::vector<int64_t> bins;
    int64_t below = 0;
    int64_t above = 0;
    double areaSquareMicrometres = detail::kAggregateNaN;
    double density = detail::kAggregateNaN;
    double areaFraction = detail::kAggregateNaN;
};

class AggregateResult::Impl {
public:
    AggregateQuery query;  // what made the groups; toJson() names it
    std::vector<AggregateGroup> groups;
};

// The way aggregate() fills a group and a result.
struct detail::AggregateAccess {
    static AggregateGroup::Impl& of(AggregateGroup& group) { return *group.impl_; }
    static AggregateQuery& queryOf(AggregateResult& result) { return result.impl_->query; }
    static std::vector<AggregateGroup>& groupsOf(AggregateResult& result) { return result.impl_->groups; }
};

} // namespace slideio::processor
