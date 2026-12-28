// Requirements: UR-RES-22
// The JSON text of an aggregate result, behind AggregateResult::toJson.
#pragma once

#include <slideio/processor/storage/aggregate_query.hpp>

#include <string>

namespace slideio::processor::detail {

// Writes `result`, which `query` asked for, as one JSON object: the measurement, the grouping,
// the statistics, the unit keys when the query has a pixel size, then the groups. A field
// that was not asked for, or is not finite, is left out.
std::string aggregateJson(const AggregateQuery& query, const AggregateResult& result);

} // namespace slideio::processor::detail
