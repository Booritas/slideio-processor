#include "storage/detail/query_builder.hpp"

#include "storage/detail/errors.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/storage/types.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace slideio::processor::detail {

namespace {

int64_t saturatingAdd(int64_t a, int64_t b) noexcept {
    if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) return std::numeric_limits<int64_t>::max();
    if (b < 0 && a < std::numeric_limits<int64_t>::min() - b) return std::numeric_limits<int64_t>::min();
    return a + b;
}

// Compares a float with an int64 exactly: -1, 0 or 1 as f is below, equal to or above v.
int compareFloat(float f, int64_t v) noexcept {
    constexpr float kTwoTo63 = 9223372036854775808.0f;
    if (f >= kTwoTo63) return 1;
    if (f < -kTwoTo63) return -1;
    const float whole = std::floor(f);  // exact; within [-2^63, 2^63), so it converts exactly
    const int64_t t = static_cast<int64_t>(whole);
    if (t != v) return t < v ? -1 : 1;
    return f > whole ? 1 : 0;
}

class SqlBuilder {
public:
    void where(const std::string& clause) {
        sql_ += " AND ";
        sql_ += clause;
    }
    void bind(int64_t v) { values_.push_back(QueryValue::ofInt64(v)); }
    void bindReal(double v) { values_.push_back(QueryValue::ofDouble(v)); }
    void bindText(const char* v) { values_.push_back(QueryValue::ofText(v)); }
    std::string& sql() { return sql_; }
    std::vector<QueryValue>& values() { return values_; }

private:
    std::string sql_;
    std::vector<QueryValue> values_;
};

// EXISTS over `from`, an assertion or edge table aliased t, matching `condition`. A row
// counts only when its asserting stage is visible (ruling S24): under CompletedOnly the
// clause joins that stage and ends with a status parameter, to which the caller binds
// Complete; under IncludeInFlight every row counts.
std::string existsVisible(const char* from, const char* condition, bool completedOnly) {
    std::string clause = std::string("EXISTS (SELECT 1 FROM ") + from;
    if (completedOnly) clause += " JOIN stages sa ON sa.id = t.stage_id";
    clause += " WHERE ";
    clause += condition;
    if (completedOnly) clause += " AND sa.status = ?";
    return clause + ")";
}

void validate(const ObjectQuery& query, const char* operation) {
    const auto inRange = [](auto value, auto last) {
        return static_cast<int32_t>(value) >= 0 && static_cast<int32_t>(value) <= static_cast<int32_t>(last);
    };
    if (!inRange(query.visibilityValue(), StageVisibility::IncludeInFlight)) {
        throwInvalid(operation, "visibility " + std::to_string(static_cast<int32_t>(query.visibilityValue())) +
                                    " is not a StageVisibility");
    }
    if (!inRange(query.labelFilterValue(), LabelFilter::UnlabelledOnly)) {
        throwInvalid(operation, "label filter " + std::to_string(static_cast<int32_t>(query.labelFilterValue())) +
                                    " is not a LabelFilter");
    }
    if (!inRange(query.attachmentValue(), AttachmentFilter::UnattachedOnly)) {
        throwInvalid(operation, "attachment filter " + std::to_string(static_cast<int32_t>(query.attachmentValue())) +
                                    " is not an AttachmentFilter");
    }
    if (query.hasWithinPolygon() && !inRange(query.withinPolygonPredicate(), SpatialPredicate::AnchorInside)) {
        throwInvalid(operation, "polygon predicate " +
                                    std::to_string(static_cast<int32_t>(query.withinPolygonPredicate())) +
                                    " is not a SpatialPredicate");
    }
    if (query.hasLimit() && query.limitValue() < 0) {
        throwInvalid(operation, "the limit " + std::to_string(query.limitValue()) + " is negative");
    }
}

} // namespace

double floatDown(int64_t v) noexcept {
    float f = static_cast<float>(v);
    while (compareFloat(f, v) > 0) f = std::nextafter(f, -std::numeric_limits<float>::infinity());
    return f;
}

double floatUp(int64_t v) noexcept {
    float f = static_cast<float>(v);
    while (compareFloat(f, v) < 0) f = std::nextafter(f, std::numeric_limits<float>::infinity());
    return f;
}

BuiltQuery buildObjectQuery(const ObjectQuery& query, const char* operation) {
    validate(query, operation);
    BuiltQuery built;
    SqlBuilder b;

    const bool hasRect = query.hasIntersecting();
    const Rect64 rect = query.intersectingValue();
    const bool hasPolygon = query.hasWithinPolygon();
    const Polygon& polygon = query.withinPolygonValue();
    const bool spatial = (hasRect && !rect.isEmpty()) || (hasPolygon && !polygon.isEmpty());

    std::string from = spatial ? " FROM object_rtree r CROSS JOIN objects o ON o.rowid = r.rowid" : " FROM objects o";
    if (query.visibilityValue() == StageVisibility::CompletedOnly) from += " JOIN stages s ON s.id = o.stage_id";
    b.sql() = " WHERE 1";

    // An empty rectangle or polygon admits nothing.
    if ((hasRect && rect.isEmpty()) || (hasPolygon && polygon.isEmpty())) b.where("0");
    if (spatial) {
        // The R*Tree box is a superset (float bounds rounded outward); the exact int64
        // columns of objects decide. With a rectangle and a polygon an object has to meet both
        // boxes, which is one search with the larger lower and the smaller upper bounds. The
        // bounds may cross when the boxes are apart: an object that reaches from one to the
        // other still matches.
        int64_t left = std::numeric_limits<int64_t>::min();
        int64_t top = std::numeric_limits<int64_t>::min();
        int64_t right = std::numeric_limits<int64_t>::max();
        int64_t bottom = std::numeric_limits<int64_t>::max();
        const auto narrow = [&](const Rect64& box) {
            left = std::max(left, box.x);
            top = std::max(top, box.y);
            right = std::min(right, saturatingAdd(box.x, box.width));
            bottom = std::min(bottom, saturatingAdd(box.y, box.height));
        };
        if (hasRect && !rect.isEmpty()) narrow(rect);
        if (hasPolygon && !polygon.isEmpty()) narrow(polygon.boundingBox());
        b.where("r.max_x >= ? AND r.min_x <= ? AND r.max_y >= ? AND r.min_y <= ?");
        b.bindReal(floatDown(left));
        b.bindReal(floatUp(right));
        b.bindReal(floatDown(top));
        b.bindReal(floatUp(bottom));
    }
    if (hasRect && !rect.isEmpty()) {
        // Half-open: the bounding box shares at least one pixel with the rectangle.
        b.where("o.min_x < ? AND o.max_x > ? AND o.min_y < ? AND o.max_y > ?");
        b.bind(saturatingAdd(rect.x, rect.width));
        b.bind(rect.x);
        b.bind(saturatingAdd(rect.y, rect.height));
        b.bind(rect.y);
    }
    if (hasPolygon && !polygon.isEmpty()) {
        // Closed: a polygon that only touches an object still meets it.
        const Rect64 box = polygon.boundingBox();
        b.where("o.min_x <= ? AND o.max_x >= ? AND o.min_y <= ? AND o.max_y >= ?");
        b.bind(box.right());
        b.bind(box.x);
        b.bind(box.bottom());
        b.bind(box.y);
        built.hasPolygon = true;
        built.polygon = polygon;
        built.predicate = query.withinPolygonPredicate();
    }
    if (query.visibilityValue() == StageVisibility::CompletedOnly) {
        b.where("s.status = ?");
        b.bind(static_cast<int64_t>(StageStatus::Complete));
    }
    if (query.hasLayer()) {
        b.where("o.layer_id = ?");
        b.bind(query.layerValue().value());
    }
    if (query.hasStage()) {
        b.where("o.stage_id = ?");
        b.bind(query.stageValue().value());
    }
    // Each clause over an assertion or edge table ends with its visibility parameter.
    const bool completedOnly = query.visibilityValue() == StageVisibility::CompletedOnly;
    const auto bindVisibility = [&] {
        if (completedOnly) b.bind(static_cast<int64_t>(StageStatus::Complete));
    };
    if (query.hasLabel()) {
        b.where("(o.label_id = ? OR " +
                existsVisible("label_assertions t", "t.object_rowid = o.rowid AND t.label_id = ?", completedOnly) +
                ")");
        b.bind(query.labelValue().value());
        b.bind(query.labelValue().value());
        bindVisibility();
    }
    if (query.labelFilterValue() != LabelFilter::Any) {
        const std::string labelled = "(o.label_id IS NOT NULL OR " +
                                     existsVisible("label_assertions t", "t.object_rowid = o.rowid", completedOnly) +
                                     ")";
        b.where(query.labelFilterValue() == LabelFilter::LabelledOnly ? labelled : "NOT " + labelled);
        bindVisibility();
    }
    if (query.attachmentValue() != AttachmentFilter::Any) {
        // The edge alone decides: the parent object's own visibility is not consulted (S20).
        const std::string attached = existsVisible("parent_edges t", "t.child_rowid = o.rowid", completedOnly);
        b.where(query.attachmentValue() == AttachmentFilter::AttachedOnly ? attached : "NOT " + attached);
        bindVisibility();
    }
    for (int32_t i = 0; i < query.measurementBoundCount(); ++i) {
        // Existential across the producer's measurements and the visible asserted ones.
        const MeasurementBound bound = query.measurementBoundAt(i);
        const char* produced =
            bound.isLowerBound
                ? "EXISTS (SELECT 1 FROM measurements m JOIN measurement_names n ON n.id = m.name_id "
                  "WHERE m.object_rowid = o.rowid AND n.name = ? AND m.value >= ?)"
                : "EXISTS (SELECT 1 FROM measurements m JOIN measurement_names n ON n.id = m.name_id "
                  "WHERE m.object_rowid = o.rowid AND n.name = ? AND m.value <= ?)";
        const char* asserted = bound.isLowerBound ? "t.object_rowid = o.rowid AND n.name = ? AND t.value >= ?"
                                                  : "t.object_rowid = o.rowid AND n.name = ? AND t.value <= ?";
        b.where(std::string("(") + produced + " OR " +
                existsVisible("measurement_assertions t JOIN measurement_names n ON n.id = t.name_id", asserted,
                              completedOnly) +
                ")");
        b.bindText(bound.name);
        b.bindReal(bound.value);
        b.bindText(bound.name);
        b.bindReal(bound.value);
        bindVisibility();
    }

    built.hasLimit = query.hasLimit();
    built.limit = query.limitValue();
    std::string limit;
    if (built.hasLimit && !built.hasPolygon) {
        limit = " LIMIT ?";
        b.bind(built.limit);
    }
    built.rowsSql = std::string("SELECT ") + kObjectColumns + from + b.sql() + " ORDER BY o.layer_id, o.anchor_id" + limit;
    built.countSql = "SELECT COUNT(*) FROM (SELECT o.rowid" + from + b.sql() + limit + ")";
    built.fromSql = std::move(from);
    built.whereSql = std::move(b.sql());
    built.values = std::move(b.values());
    return built;
}

void bindValues(Statement& statement, const std::vector<QueryValue>& values) {
    int index = 1;
    for (const QueryValue& value : values) {
        switch (value.type) {
        case QueryValue::Type::Int64:
            statement.bindInt64(index, value.integer);
            break;
        case QueryValue::Type::Double:
            statement.bindDouble(index, value.real);
            break;
        case QueryValue::Type::Text:
            statement.bindText(index, value.text);
            break;
        }
        ++index;
    }
}

} // namespace slideio::processor::detail
