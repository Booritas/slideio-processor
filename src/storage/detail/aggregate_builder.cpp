#include "storage/detail/aggregate_builder.hpp"

#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/storage/types.hpp>

#include <iterator>
#include <utility>

namespace slideio::processor::detail {

BuiltAggregate buildAggregate(const AggregateQuery& query, const char* operation) {
    BuiltAggregate built;
    built.selection = buildObjectQuery(query.selectionValue(), operation);
    std::vector<QueryValue>& values = built.values;
    // An assertion or edge counts only when its asserting stage is visible (ruling S24), as
    // in the selection's own filters.
    const bool completedOnly = query.selectionValue().visibilityValue() == StageVisibility::CompletedOnly;
    const auto bindVisibility = [&] {
        if (completedOnly) values.push_back(QueryValue::ofInt64(static_cast<int64_t>(StageStatus::Complete)));
    };

    // Parameters are bound in the order they appear: the columns, the join, the selection.
    std::string value = "NULL";
    if (*query.measurementName() != '\0') {
        const std::string named = "name_id = (SELECT id FROM measurement_names WHERE name = ?)";
        const std::string completed = completedOnly ? " AND sa.status = ?" : "";
        const std::string asserted =
            "(SELECT t.value FROM measurement_assertions t JOIN stages sa ON sa.id = t.stage_id "
            "WHERE t.object_rowid = o.rowid AND t." + named;
        if (query.hasAssertedBy()) {
            // One stage's assertion, the producer's measurement ignored.
            value = asserted + " AND t.stage_id = ?" + completed + " LIMIT 1)";
            values.push_back(QueryValue::ofText(query.measurementName()));
            values.push_back(QueryValue::ofInt64(query.assertedByValue().value()));
            bindVisibility();
        } else {
            // A stage that never completed has completion time 0; under IncludeInFlight a
            // Running stage is the newest work on the name and ranks first, so a running
            // classifier's value supersedes the completed one it replaces. Under
            // CompletedOnly the status filter leaves only Complete stages and the Running
            // test is a constant.
            value = "COALESCE((SELECT m.value FROM measurements m WHERE m.object_rowid = o.rowid AND m." +
                    named + "), " + asserted + completed +
                    " ORDER BY sa.status = ? DESC, sa.completed_at_ms DESC, sa.id DESC LIMIT 1))";
            values.push_back(QueryValue::ofText(query.measurementName()));
            values.push_back(QueryValue::ofText(query.measurementName()));
            bindVisibility();
            values.push_back(QueryValue::ofInt64(static_cast<int64_t>(StageStatus::Running)));
        }
    }
    const std::string area = "(SELECT m.value FROM measurements m WHERE m.object_rowid = o.rowid AND "
                             "m.name_id = (SELECT id FROM measurement_names WHERE name = 'area') AND m.unit = ?)";
    values.push_back(QueryValue::ofInt64(static_cast<int64_t>(MeasurementUnit::SquarePixels)));

    // The conditions sit in the ON clause, so an object without a visible row keeps a NULL key.
    const std::string visible =
        completedOnly ? " AND EXISTS (SELECT 1 FROM stages sk WHERE sk.id = k.stage_id AND sk.status = ?)" : "";
    std::string key = "NULL";
    std::string keyAnchor = "NULL";
    std::string join;
    switch (query.groupBy()) {
        case GroupBy::ProducerLabel:
            key = "o.label_id";
            break;
        case GroupBy::LabelsOfStage:
            key = "k.label_id";
            join = " LEFT JOIN label_assertions k ON k.object_rowid = o.rowid AND k.stage_id = ?" + visible;
            values.push_back(QueryValue::ofInt64(query.groupStage().value()));
            bindVisibility();
            break;
        case GroupBy::Parent:
            key = "p.layer_id";
            keyAnchor = "p.anchor_id";
            join = " LEFT JOIN parent_edges k ON k.child_rowid = o.rowid" + visible +
                   " LEFT JOIN objects p ON p.rowid = k.parent_rowid";
            bindVisibility();
            break;
        case GroupBy::None:
        case GroupBy::RegionsOf:
            break;
    }

    // The object id breaks ties, so that sums do not depend on the order of arrival (UR-QA-3).
    built.rowsSql = "SELECT o.rowid, o.layer_id, o.anchor_id, " + key + " AS group_key, " + keyAnchor +
                    " AS group_anchor, " + value + " AS group_value, " + area + " AS object_area" +
                    (built.selection.hasPolygon ? ", o.geometry" : "") + built.selection.fromSql + join +
                    built.selection.whereSql +
                    " ORDER BY group_key IS NULL, group_key, group_anchor, group_value, o.layer_id, o.anchor_id";
    values.insert(values.end(), std::make_move_iterator(built.selection.values.begin()),
                  std::make_move_iterator(built.selection.values.end()));
    built.selection.values.clear();
    return built;
}

} // namespace slideio::processor::detail
