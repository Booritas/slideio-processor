// Requirements: UR-RES-22
#pragma once

// The statement behind aggregate(): one row per (object, group key), ordered by key and
// then by value, which aggregate_reduce.cpp reduces in one pass.

#include "storage/detail/query_builder.hpp"

#include <slideio/processor/storage/aggregate_query.hpp>

#include <string>
#include <vector>

namespace slideio::processor::detail {

// The columns of BuiltAggregate::rowsSql. The key is NULL for an object in no group (and
// for GroupBy::None): a label id in kAggregateKey, or a parent object's layer_id in
// kAggregateKey and its anchor_id in kAggregateKeyAnchor.
inline constexpr int kAggregateKey = 3;        // 0 to 2: o.rowid, o.layer_id, o.anchor_id
inline constexpr int kAggregateKeyAnchor = 4;  // NULL unless the key is an object
inline constexpr int kAggregateValue = 5;      // the measurement; NULL when the object has none
inline constexpr int kAggregateArea = 6;       // the producer's area in square pixels, or NULL
inline constexpr int kAggregateGeometry = 7;   // only when selection.hasPolygon

// An AggregateQuery as SQL.
struct BuiltAggregate {
    std::string rowsSql;
    std::vector<QueryValue> values;  // bound in order
    // The selection. With hasPolygon, matchesPolygon(selection, geometry) decides each row.
    BuiltQuery selection;
};

// Builds the statement for `query`, which has passed validate(). RegionsOf gives no key: the
// caller runs the statement once per region, with the region as the selection's polygon.
// Throws InvalidArgumentError, naming `operation`, for a selection value outside its
// enumeration; std::bad_alloc.
BuiltAggregate buildAggregate(const AggregateQuery& query, const char* operation);

} // namespace slideio::processor::detail
