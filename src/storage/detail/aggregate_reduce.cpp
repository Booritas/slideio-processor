// Requirements: UR-RES-22
#include "storage/detail/aggregate_reduce.hpp"

#include "storage/detail/aggregate_accumulator.hpp"
#include "storage/detail/errors.hpp"
#include "storage/detail/object_lookup.hpp"
#include "storage/detail/query_builder.hpp"
#include "storage/detail/sqlite.hpp"
#include "storage/detail/store_impl.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/storage/layer_registry.hpp>

#include <cstdint>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
// Set by setAggregateRegionHookForTesting.
void (*regionHook)(void*) = nullptr;
void* regionHookState = nullptr;
#endif

// The key columns of one row.
struct GroupKey {
    bool grouped = false;  // false for a NULL key
    int64_t key = 0;       // the label id, or the parent's layer id
    int64_t anchor = 0;    // the parent's packed anchor

    bool operator==(const GroupKey& other) const noexcept {
        return grouped == other.grouped && key == other.key && anchor == other.anchor;
    }
};

GroupKey keyOf(const Statement& row) {
    GroupKey key;
    key.grouped = !row.columnIsNull(kAggregateKey);
    if (key.grouped) {
        key.key = row.columnInt64(kAggregateKey);
        key.anchor = row.columnInt64(kAggregateKeyAnchor);  // 0 when NULL
    }
    return key;
}

} // namespace

void reduceRows(sqlite3* db, const BuiltAggregate& built, const AggregateQuery& query,
                const RowScope& scope, std::unordered_set<int64_t>* claimed, const CancellationToken& token,
                std::vector<AggregateGroup>& groups) {
    const GroupBy groupBy = query.groupBy();
    const bool inRegion = scope.region.isValid();
    // These are groups whatever includeUngrouped() says, and exist even without a row.
    const bool always = groupBy == GroupBy::None || inRegion;
    const double pixelSize = query.hasPixelSize() ? query.pixelSizeValue() : kAggregateNaN;
    GroupAccumulator accumulator(query);
    GroupKey current;
    const auto finish = [&] {
        if (!current.grouped && !always && !query.includesUngrouped()) return;
        AggregateGroup group;
        auto& impl = AggregateAccess::of(group);
        impl.kind = groupBy;
        if (inRegion) {
            impl.object = scope.region;
        } else if (current.grouped && groupBy == GroupBy::Parent) {
            impl.object = objectIdOf(current.key, current.anchor);
        } else if (current.grouped) {
            impl.label = LabelId(static_cast<int32_t>(current.key));
        }
        accumulator.writeTo(group, scope.areaPixels, pixelSize);
        groups.push_back(std::move(group));
    };

    Statement select(db, built.rowsSql.c_str());
    bindValues(select, built.values);
    Polygon geometry;
    bool open = always;
    for (int64_t row = 1; select.step(); ++row) {
        if (row % kRowsPerCancellationCheck == 0) token.throwIfCancelled();
        if (built.selection.hasPolygon) {
            decodeRowGeometry(select, geometry, kAggregateGeometry);
            if (!matchesPolygon(built.selection, geometry)) continue;
        }
        if (claimed != nullptr) {
            const int64_t rowid = select.columnInt64(0);
            if (inRegion) {
                claimed->insert(rowid);
            } else if (claimed->count(rowid) != 0) {
                continue;
            }
        }
        const GroupKey key = keyOf(select);
        if (!open || !(key == current)) {
            if (open) finish();
            accumulator.clear();
            current = key;
            open = true;
        }
        accumulator.addObject();
        if (!select.columnIsNull(kAggregateValue)) {
            accumulator.addValue(select.columnDouble(kAggregateValue));
        }
        if (!select.columnIsNull(kAggregateArea)) {
            accumulator.addArea(select.columnDouble(kAggregateArea));
        }
    }
    if (open) finish();
}

void reduceRegions(sqlite3* db, Cursor& regions, const AggregateQuery& query, const char* operation,
                   const CancellationToken& token, std::vector<AggregateGroup>& groups) {
    std::unordered_set<int64_t> claimed;
    std::unordered_set<int64_t>* const claims = query.includesUngrouped() ? &claimed : nullptr;
    while (regions.next()) {
        const ObjectRecord& region = regions.current();
        ObjectQuery inside(query.selectionValue());
        inside.withinPolygon(region.geometry(), SpatialPredicate::AnchorInside);
        AggregateQuery regionQuery(query);
        regionQuery.selection(inside);
        const RowScope scope{region.id(), region.geometry().area()};
        reduceRows(db, buildAggregate(regionQuery, operation), regionQuery, scope, claims, token, groups);
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        if (regionHook != nullptr) regionHook(regionHookState);
#endif
        token.throwIfCancelled();
    }
    if (claims != nullptr) {
        reduceRows(db, buildAggregate(query, operation), query, RowScope(), claims, token, groups);
    }
}

CursorPtr openRegions(Store& store, const AggregateQuery& query, const char* operation) {
    const LayerId layer = query.groupLayer();
    bool semantic = false;
    try {
        semantic = store.layers().kind(layer) == LayerKind::Semantic;
    } catch (const InvalidArgumentError&) {  // an unknown layer
    }
    if (!semantic) {
        throwInvalid(operation, "layer " + std::to_string(layer.value()) + " is not semantic");
    }
    ObjectQuery regions(query.regionsValue());
    regions.layer(layer).visibility(query.selectionValue().visibilityValue());
    // As ObjectStore::query does, but refusing in the name of this operation.
    BuiltQuery built = buildObjectQuery(regions, operation);
    return openObjectCursor(storeImplOf(store).acquireRead(operation), std::move(built));
}

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
void setAggregateRegionHookForTesting(void (*hook)(void*), void* state) {
    regionHook = hook;
    regionHookState = state;
}
#endif

} // namespace slideio::processor::detail
