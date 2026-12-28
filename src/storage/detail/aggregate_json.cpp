// Requirements: UR-RES-22
#include "storage/detail/aggregate_json.hpp"

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace slideio::processor::detail {

namespace {

using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

constexpr const char* kStatisticNames[] = {"Count", "Sum",        "Mean",      "StdDev",  "Min",
                                           "Max",   "Percentile", "Histogram", "Density", "AreaFraction"};
constexpr const char* kGroupByNames[] = {"None", "ProducerLabel", "LabelsOfStage", "Parent", "RegionsOf"};

void writeText(JsonWriter& json, const char* text) {
    json.String(text, static_cast<rapidjson::SizeType>(std::strlen(text)));
}

// Writes the member, or nothing: JSON has neither NaN nor infinity.
void writeNumber(JsonWriter& json, const char* name, double value) {
    if (!std::isfinite(value)) return;
    json.Key(name);
    json.Double(value);
}

void writeKey(JsonWriter& json, const AggregateGroup& group) {
    json.Key("key");
    if (group.label().isValid()) {
        json.StartObject();
        json.Key("label");
        writeText(json, group.labelName());
        json.EndObject();
    } else if (group.object().isValid()) {
        const Point64 anchor = group.object().anchorPoint();
        json.StartObject();
        json.Key("object");
        json.StartObject();
        json.Key("layer");
        json.Int(group.object().layer().value());
        json.Key("anchor");
        json.StartArray();
        json.Int64(anchor.x);
        json.Int64(anchor.y);
        json.EndArray();
        json.EndObject();
        json.EndObject();
    } else {
        json.Null();
    }
}

void writeGroup(JsonWriter& json, const AggregateQuery& query, const AggregateGroup& group) {
    json.StartObject();
    writeKey(json, group);
    json.Key("count");
    json.Int64(group.count());
    json.Key("measured");
    json.Int64(group.measured());
    if (query.hasStatistic(Statistic::Sum)) writeNumber(json, "sum", group.sum());
    if (query.hasStatistic(Statistic::Mean)) writeNumber(json, "mean", group.mean());
    if (query.hasStatistic(Statistic::StdDev)) writeNumber(json, "stdDev", group.stdDev());
    if (query.hasStatistic(Statistic::Min)) writeNumber(json, "min", group.min());
    if (query.hasStatistic(Statistic::Max)) writeNumber(json, "max", group.max());
    // Without a measured object every percentile is undefined.
    if (group.percentileCount() > 0 && group.measured() > 0) {
        json.Key("percentiles");
        json.StartArray();
        for (int32_t i = 0; i < group.percentileCount(); ++i) {
            json.StartObject();
            writeNumber(json, "p", query.percentileAt(i));
            writeNumber(json, "value", group.percentileAt(i));
            json.EndObject();
        }
        json.EndArray();
    }
    if (query.hasStatistic(Statistic::Histogram)) {
        json.Key("histogram");
        json.StartObject();
        json.Key("edges");
        json.StartArray();
        for (int32_t i = 0; i < query.histogramEdgeCount(); ++i) json.Double(query.histogramEdgeAt(i));
        json.EndArray();
        json.Key("counts");
        json.StartArray();
        for (int32_t i = 0; i < group.binCount(); ++i) json.Int64(group.binAt(i));
        json.EndArray();
        json.Key("below");
        json.Int64(group.belowFirstEdge());
        json.Key("above");
        json.Int64(group.aboveLastEdge());
        json.EndObject();
    }
    const bool density = query.hasStatistic(Statistic::Density);
    const bool fraction = query.hasStatistic(Statistic::AreaFraction);
    if (density || fraction) writeNumber(json, "areaSquareMicrometres", group.areaSquareMicrometres());
    if (density) writeNumber(json, "densityPerSquareMillimetre", group.densityPerSquareMillimetre());
    if (fraction) writeNumber(json, "areaFraction", group.areaFraction());
    json.EndObject();
}

} // namespace

std::string aggregateJson(const AggregateQuery& query, const AggregateResult& result) {
    rapidjson::StringBuffer text;
    JsonWriter json(text);
    json.StartObject();
    if (*query.measurementName() != '\0') {
        json.Key("measurement");
        writeText(json, query.measurementName());
    }
    if (query.hasAssertedBy()) {
        json.Key("assertedBy");
        json.Int64(query.assertedByValue().value());
    }
    json.Key("groupBy");
    writeText(json, kGroupByNames[static_cast<int32_t>(query.groupBy())]);
    json.Key("statistics");
    json.StartArray();
    for (int32_t i = 0; i <= static_cast<int32_t>(Statistic::AreaFraction); ++i) {
        if (query.hasStatistic(static_cast<Statistic>(i))) writeText(json, kStatisticNames[i]);
    }
    json.EndArray();
    if (query.hasPixelSize()) {
        json.Key("areaUnit");
        json.String("um2");
        json.Key("densityUnit");
        json.String("per_mm2");
    }
    json.Key("groups");
    json.StartArray();
    for (int32_t i = 0; i < result.groupCount(); ++i) writeGroup(json, query, result.groupAt(i));
    json.EndArray();
    json.EndObject();
    return std::string(text.GetString(), text.GetSize());
}

} // namespace slideio::processor::detail
