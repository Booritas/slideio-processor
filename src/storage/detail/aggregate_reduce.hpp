// Requirements: UR-RES-22
// The reduction behind aggregate(): the rows of a built statement into groups, once for a
// plain query and once per region (plus the ungrouped rest) under GroupBy::RegionsOf.
#pragma once

#include "storage/detail/aggregate_builder.hpp"
#include "storage/detail/aggregate_impl.hpp"

#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/storage/aggregate_query.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/types.hpp>

#include <cstdint>
#include <unordered_set>
#include <vector>

struct sqlite3;

namespace slideio::processor::detail {

inline constexpr int64_t kRowsPerCancellationCheck = 4096;

// What the rows of one statement are grouped into beyond their key columns.
struct RowScope {
    ObjectId region;           // valid: all rows form this region's group, even when there are none
    double areaPixels = kAggregateNaN;  // the area of every group, in square pixels
};

// Runs the statement of `query` and appends its groups to `groups`, the label names aside.
// `claimed` holds the rowids of the objects regions hold: a region's rows are added to it, and
// a RegionsOf statement without a region skips them. It is null when nobody needs it.
// Checks `token` every kRowsPerCancellationCheck rows.
void reduceRows(sqlite3* db, const BuiltAggregate& built, const AggregateQuery& query, const RowScope& scope,
                std::unordered_set<int64_t>* claimed, const CancellationToken& token,
                std::vector<AggregateGroup>& groups);

// Appends one group per region of `query`, which groups by RegionsOf, in ObjectId order and
// then the group of the objects no region holds. Every object is read from the snapshot of
// the transaction open on `db`; `regions` has its own.
void reduceRegions(sqlite3* db, Cursor& regions, const AggregateQuery& query, const char* operation,
                   const CancellationToken& token, std::vector<AggregateGroup>& groups);

// Opens the regions of `query`. Throws InvalidArgumentError when their layer is unknown or
// not semantic, or when their query holds a value outside its enumeration.
CursorPtr openRegions(Store& store, const AggregateQuery& query, const char* operation);

} // namespace slideio::processor::detail
