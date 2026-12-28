// Requirements: UR-STG-4, UR-STG-13, UR-STG-14, UR-RES-11, UR-RES-20, UR-SEG-11
#include <workspace/detail/stage_record.hpp>

#include "core/detail/diagnostics.hpp"
#include <pipeline/detail/parameters_json.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

using Writer = rapidjson::Writer<rapidjson::StringBuffer>;

[[noreturn]] void fail(const std::string& what) { throw InvalidArgumentError(("stage record: " + what).c_str()); }

const char* contentName(LayerRasterContent content) {
    switch (content) {
        case LayerRasterContent::Label:
            return "Label";
        case LayerRasterContent::Membership:
            return "Membership";
        case LayerRasterContent::ObjectAnchor:
            return "ObjectAnchor";
    }
    return nullptr;
}

bool contentFromName(const std::string& name, LayerRasterContent& out) {
    for (LayerRasterContent c : {LayerRasterContent::Label, LayerRasterContent::Membership,
                                 LayerRasterContent::ObjectAnchor}) {
        if (name == contentName(c)) {
            out = c;
            return true;
        }
    }
    return false;
}

const char* predicateName(SpatialPredicate predicate) {
    switch (predicate) {
        case SpatialPredicate::ContainedBy: return "ContainedBy";
        case SpatialPredicate::AnchorInside: return "AnchorInside";
        case SpatialPredicate::Intersects: break;
    }
    return "Intersects";
}

const char* importKindName(ImportKind kind) { return kind == ImportKind::LabelMask ? "LabelMask" : "GeoJson"; }

const char* importPolicyName(ImportPolicy policy) {
    return policy == ImportPolicy::Permissive ? "Permissive" : "Strict";
}

// Names the registries give, so an id they do not hold is reported against the stage.
class Namer {
public:
    Namer(const StageDefinition& definition, const LayerRegistry& layers, const RasterRegistry& rasters)
        : stage_(definition.name()), layers_(layers), rasters_(rasters) {}

    const char* layer(LayerId id) const {
        try {
            return layers_.name(id);
        } catch (const InvalidArgumentError&) {
            fail("stage '" + stage_ + "' declares a layer the store does not hold");
        }
    }
    const char* raster(RasterId id) const {
        try {
            return rasters_.name(id);
        } catch (const InvalidArgumentError&) {
            fail("stage '" + stage_ + "' declares a raster the store does not hold");
        }
    }

private:
    std::string stage_;
    const LayerRegistry& layers_;
    const RasterRegistry& rasters_;
};

void writeLayerList(Writer& w, const Namer& namer, const std::vector<LayerId>& ids) {
    w.StartArray();
    for (LayerId id : ids) {
        w.String(namer.layer(id));
    }
    w.EndArray();
}

// The record is read through a document the loader has already type-checked.
const rapidjson::Value& member(const rapidjson::Value& object, const char* key, const char* context) {
    const auto it = object.FindMember(key);
    if (it == object.MemberEnd()) {
        fail(std::string(context) + " lacks the member '" + key + "'");
    }
    return it->value;
}

std::string stringOf(const rapidjson::Value& value, const char* what) {
    if (!value.IsString()) {
        fail(std::string(what) + " is not a string");
    }
    return std::string(value.GetString(), value.GetStringLength());
}

LayerId layerNamed(const LayerRegistry& layers, const std::string& name) {
    LayerId id;
    if (!layers.find(name.c_str(), id)) {
        fail("the store holds no layer '" + name + "'");
    }
    return id;
}

RasterId rasterNamed(const RasterRegistry& rasters, const std::string& name) {
    RasterId id;
    if (!rasters.find(name.c_str(), id)) {
        fail("the store holds no raster '" + name + "'");
    }
    return id;
}

// Writes the bounds of one direction as an array of {"name", "value"}, in the query's order.
void writeBounds(Writer& w, const std::string& stage, const ObjectQuery& query, bool lower) {
    w.StartArray();
    for (int32_t i = 0; i < query.measurementBoundCount(); ++i) {
        const MeasurementBound b = query.measurementBoundAt(i);
        if (b.isLowerBound != lower) continue;
        if (!std::isfinite(b.value)) {
            fail("stage '" + stage + "' filters on a non-finite value of the measurement '" + b.name + "'");
        }
        w.StartObject();
        w.Key("name");
        w.String(b.name);
        w.Key("value");
        w.Double(b.value == 0.0 ? 0.0 : b.value); // -0.0 is written as 0.0
        w.EndObject();
    }
    w.EndArray();
}

// The query of a layer raster or a selection, written only when it filters more than its layer.
void writeQuery(Writer& w, const StageDefinition& definition, const ObjectQuery& query, const Store& store) {
    if (canonicalQueryText(query).empty()) return;
    w.Key("query");
    w.StartObject();
    if (query.hasStage()) {
        w.Key("stage");
        try {
            w.String(store.stageStates().name(query.stageValue()));
        } catch (const InvalidArgumentError&) {
            fail("stage '" + std::string(definition.name()) + "' filters on a stage the store does not hold");
        }
    }
    if (query.hasLabel()) {
        w.Key("label");
        try {
            w.String(store.vocabulary().name(query.labelValue()));
        } catch (const InvalidArgumentError&) {
            fail("stage '" + std::string(definition.name()) + "' filters on a label the store does not hold");
        }
    }
    if (query.labelFilterValue() != LabelFilter::Any) {
        w.Key("labelFilter");
        w.String(query.labelFilterValue() == LabelFilter::LabelledOnly ? "LabelledOnly" : "UnlabelledOnly");
    }
    if (query.attachmentValue() != AttachmentFilter::Any) {
        w.Key("attachment");
        w.String(query.attachmentValue() == AttachmentFilter::AttachedOnly ? "AttachedOnly" : "UnattachedOnly");
    }
    if (query.hasIntersecting()) {
        const Rect64 r = query.intersectingValue();
        w.Key("intersecting");
        w.StartArray();
        w.Int64(r.x);
        w.Int64(r.y);
        w.Int64(r.width);
        w.Int64(r.height);
        w.EndArray();
    }
    if (query.hasWithinPolygon()) {
        const Polygon& polygon = query.withinPolygonValue();
        w.Key("within");
        w.StartObject();
        w.Key("predicate");
        w.String(predicateName(query.withinPolygonPredicate()));
        w.Key("rings");
        w.StartArray();
        std::vector<Point64> points;
        for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
            points.resize(static_cast<size_t>(polygon.ringPointCount(ring)));
            polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
            w.StartObject();
            w.Key("hole");
            w.Bool(polygon.ringIsHole(ring));
            w.Key("points");
            w.StartArray();
            for (const Point64& p : points) {
                w.StartArray();
                w.Int64(p.x);
                w.Int64(p.y);
                w.EndArray();
            }
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();
    }
    bool anyLower = false, anyUpper = false;
    for (int32_t i = 0; i < query.measurementBoundCount(); ++i) {
        (query.measurementBoundAt(i).isLowerBound ? anyLower : anyUpper) = true;
    }
    if (anyLower) {
        w.Key("atLeast");
        writeBounds(w, definition.name(), query, true);
    }
    if (anyUpper) {
        w.Key("atMost");
        writeBounds(w, definition.name(), query, false);
    }
    w.EndObject();
}

int64_t integerOf(const rapidjson::Value& value, const char* what) {
    if (!value.IsInt64()) {
        fail(std::string(what) + " is not an integer");
    }
    return value.GetInt64();
}

void readBounds(const rapidjson::Value& list, bool lower, ObjectQuery& query) {
    if (!list.IsArray()) {
        fail("a query bound list is not an array");
    }
    for (const rapidjson::Value& b : list.GetArray()) {
        if (!b.IsObject()) {
            fail("a query bound is not an object");
        }
        const std::string name = stringOf(member(b, "name", "a query bound"), "a query bound 'name'");
        const rapidjson::Value& value = member(b, "value", "a query bound");
        if (!value.IsNumber()) {
            fail("a query bound 'value' is not a number");
        }
        if (lower) {
            query.measurementAtLeast(name.c_str(), value.GetDouble());
        } else {
            query.measurementAtMost(name.c_str(), value.GetDouble());
        }
    }
}

Polygon readRings(const rapidjson::Value& rings) {
    if (!rings.IsArray()) {
        fail("the query's 'rings' is not an array");
    }
    Polygon polygon;
    for (const rapidjson::Value& ring : rings.GetArray()) {
        if (!ring.IsObject()) {
            fail("a query ring is not an object");
        }
        const rapidjson::Value& hole = member(ring, "hole", "a query ring");
        if (!hole.IsBool()) {
            fail("a query ring 'hole' is not a boolean");
        }
        const rapidjson::Value& points = member(ring, "points", "a query ring");
        if (!points.IsArray()) {
            fail("a query ring 'points' is not an array");
        }
        std::vector<Point64> pts;
        pts.reserve(points.Size());
        for (const rapidjson::Value& pt : points.GetArray()) {
            if (!pt.IsArray() || pt.Size() != 2) {
                fail("a query ring point is not [x, y]");
            }
            pts.push_back(Point64{integerOf(pt[0], "a query ring coordinate"),
                                  integerOf(pt[1], "a query ring coordinate")});
        }
        try {
            polygon.addRing(pts.data(), static_cast<int64_t>(pts.size()), hole.GetBool());
        } catch (const InvalidArgumentError& e) {
            fail(std::string("a query ring is invalid: ") + e.what());
        }
    }
    return polygon;
}

// The query of one 'readsLayersAsRaster' entry or of 'selectsObjects': its layer, and the
// filters of its "query" object when it has one.
ObjectQuery readQuery(const rapidjson::Value& entry, LayerId layer, const Store& store) {
    ObjectQuery query;
    query.layer(layer);
    const auto found = entry.FindMember("query");
    if (found == entry.MemberEnd()) return query;
    const rapidjson::Value& q = found->value;
    if (!q.IsObject()) {
        fail("a 'query' is not an object");
    }
    if (q.HasMember("stage")) {
        const std::string name = stringOf(q["stage"], "the query's 'stage'");
        StageId id;
        if (!store.stageStates().find(name.c_str(), id)) {
            fail("the store holds no stage '" + name + "'");
        }
        query.stage(id);
    }
    if (q.HasMember("label")) {
        const std::string name = stringOf(q["label"], "the query's 'label'");
        LabelId id;
        if (!store.vocabulary().find(name.c_str(), id)) {
            fail("the store holds no label '" + name + "'");
        }
        query.label(id);
    }
    if (q.HasMember("labelFilter")) {
        const std::string name = stringOf(q["labelFilter"], "the query's 'labelFilter'");
        if (name == "LabelledOnly") {
            query.labelFilter(LabelFilter::LabelledOnly);
        } else if (name == "UnlabelledOnly") {
            query.labelFilter(LabelFilter::UnlabelledOnly);
        } else if (name != "Any") {
            fail("'" + name + "' is not a label filter");
        }
    }
    if (q.HasMember("attachment")) {
        const std::string name = stringOf(q["attachment"], "the query's 'attachment'");
        if (name == "AttachedOnly") {
            query.attachment(AttachmentFilter::AttachedOnly);
        } else if (name == "UnattachedOnly") {
            query.attachment(AttachmentFilter::UnattachedOnly);
        } else if (name != "Any") {
            fail("'" + name + "' is not an attachment filter");
        }
    }
    if (q.HasMember("intersecting")) {
        const rapidjson::Value& r = q["intersecting"];
        if (!r.IsArray() || r.Size() != 4) {
            fail("the query's 'intersecting' is not [x, y, w, h]");
        }
        const char* what = "the query's 'intersecting' element";
        query.intersecting(
            Rect64{integerOf(r[0], what), integerOf(r[1], what), integerOf(r[2], what), integerOf(r[3], what)});
    }
    if (q.HasMember("within")) {
        const rapidjson::Value& within = q["within"];
        if (!within.IsObject()) {
            fail("the query's 'within' is not an object");
        }
        const std::string predicateText = stringOf(member(within, "predicate", "the query's 'within'"), "'predicate'");
        SpatialPredicate predicate = SpatialPredicate::Intersects;
        if (predicateText == "ContainedBy") {
            predicate = SpatialPredicate::ContainedBy;
        } else if (predicateText == "AnchorInside") {
            predicate = SpatialPredicate::AnchorInside;
        } else if (predicateText != "Intersects") {
            fail("'" + predicateText + "' is not a spatial predicate");
        }
        query.withinPolygon(readRings(member(within, "rings", "the query's 'within'")), predicate);
    }
    if (q.HasMember("atLeast")) readBounds(q["atLeast"], true, query);
    if (q.HasMember("atMost")) readBounds(q["atMost"], false, query);
    return query;
}

const rapidjson::Value& arrayMember(const rapidjson::Value& object, const char* key) {
    const rapidjson::Value& v = member(object, key, "the record");
    if (!v.IsArray()) {
        fail(std::string("'") + key + "' is not an array");
    }
    return v;
}

void writeImport(Writer& w, const StageDefinition& d) {
    w.StartObject();
    w.Key("kind");
    w.String(importKindName(d.importKind()));
    w.Key("path");
    w.String(d.importPath());
    w.Key("policy");
    w.String(importPolicyName(d.importPolicyValue()));
    w.Key("labelValues");
    w.StartObject();
    for (int32_t i = 0; i < d.labelValueCount(); ++i) { // ascending by value
        w.Key(std::to_string(d.labelValueAt(i)).c_str());
        w.String(d.labelNameAt(i));
    }
    w.EndObject();
    w.EndObject();
}

// A 'labelValues' key: the decimal text of an int64 exactly as writeImport gives it.
int64_t labelValueOf(const std::string& key) {
    int64_t value = 0;
    const char* end = key.data() + key.size();
    const std::from_chars_result parsed = std::from_chars(key.data(), end, value);
    if (parsed.ec != std::errc() || parsed.ptr != end || std::to_string(value) != key) {
        fail("the import's 'labelValues' key '" + key + "' is not a decimal integer");
    }
    return value;
}

void readImport(const rapidjson::Value& import, StageDefinition& def) {
    if (!import.IsObject()) {
        fail("'import' is not an object");
    }
    const std::string kindText = stringOf(member(import, "kind", "the 'import'"), "the import's 'kind'");
    ImportKind kind = ImportKind::GeoJson;
    if (kindText == importKindName(ImportKind::LabelMask)) {
        kind = ImportKind::LabelMask;
    } else if (kindText != importKindName(ImportKind::GeoJson)) {
        fail("the import's 'kind' '" + kindText + "' is not an import kind");
    }
    def.importsFile(kind, stringOf(member(import, "path", "the 'import'"), "the import's 'path'").c_str());
    const std::string policyText = stringOf(member(import, "policy", "the 'import'"), "the import's 'policy'");
    if (policyText == importPolicyName(ImportPolicy::Permissive)) {
        def.importPolicy(ImportPolicy::Permissive);
    } else if (policyText != importPolicyName(ImportPolicy::Strict)) {
        fail("the import's 'policy' '" + policyText + "' is not an import policy");
    }
    const rapidjson::Value& labels = member(import, "labelValues", "the 'import'");
    if (!labels.IsObject()) {
        fail("the import's 'labelValues' is not an object");
    }
    for (const auto& entry : labels.GetObject()) {
        const int64_t value = labelValueOf(std::string(entry.name.GetString(), entry.name.GetStringLength()));
        const std::string label = stringOf(entry.value, "a label of the import's 'labelValues'");
        if (label.empty()) {
            fail("a label of the import's 'labelValues' is empty");
        }
        def.labelValue(value, label.c_str());
    }
}

void writeObjectRule(Writer& w, const Namer& namer, const StageDefinition& d, const Store& store) {
    const ObjectQuery& selection = d.selection(); // throws when the stage selects no objects
    w.Key("selectsObjects");
    w.StartObject();
    w.Key("layer");
    w.String(namer.layer(selection.layerValue()));
    writeQuery(w, d, selection, store);
    w.EndObject();
    w.Key("objectRule");
    w.StartObject();
    w.Key("name");
    w.String(d.objectRuleName());
    w.Key("parameters");
    parametersToJson(d.objectRuleParameters(), w);
    w.EndObject();
}

void readRule(const rapidjson::Value& rule, StageDefinition& def) {
    if (!rule.IsObject()) {
        fail("'objectRule' is not an object");
    }
    const std::string name = stringOf(member(rule, "name", "the 'objectRule'"), "the object rule's 'name'");
    if (name.empty()) {
        fail("the object rule's 'name' is empty");
    }
    def.objectRule(name.c_str(), parametersFromJson(member(rule, "parameters", "the 'objectRule'"),
                                                    "stage record: the 'objectRule'"));
}

void readObjectRule(const rapidjson::Value& record, const Store& store, StageDefinition& def) {
    const rapidjson::Value& selection = member(record, "selectsObjects", "the record");
    if (!selection.IsObject()) {
        fail("'selectsObjects' is not an object");
    }
    const std::string layer = stringOf(member(selection, "layer", "the 'selectsObjects'"), "the selection's 'layer'");
    def.selectsObjects(readQuery(selection, layerNamed(store.layers(), layer), store));
    readRule(member(record, "objectRule", "the record"), def);
}

// The object rule of two definitions; a selection without a rule cannot be declared.
bool sameObjectRule(const StageDefinition& a, const StageDefinition& b) {
    if (a.hasObjectRule() != b.hasObjectRule()) return false;
    if (!a.hasObjectRule()) return true;
    if (StageDefinitionAccess::hasSelection(a) != StageDefinitionAccess::hasSelection(b)) return false;
    if (StageDefinitionAccess::hasSelection(a) &&
        (a.selection().layerValue() != b.selection().layerValue() ||
         canonicalQueryText(a.selection()) != canonicalQueryText(b.selection()))) {
        return false;
    }
    return std::strcmp(a.objectRuleName(), b.objectRuleName()) == 0 &&
           parametersEqual(a.objectRuleParameters(), b.objectRuleParameters());
}

// The import of two definitions; a policy or label values without an import declare nothing.
bool sameImport(const StageDefinition& a, const StageDefinition& b) {
    if (a.hasImport() != b.hasImport()) return false;
    if (!a.hasImport()) return true;
    if (a.importKind() != b.importKind() || std::strcmp(a.importPath(), b.importPath()) != 0 ||
        a.importPolicyValue() != b.importPolicyValue() || a.labelValueCount() != b.labelValueCount()) {
        return false;
    }
    for (int32_t i = 0; i < a.labelValueCount(); ++i) {
        if (a.labelValueAt(i) != b.labelValueAt(i) || std::strcmp(a.labelNameAt(i), b.labelNameAt(i)) != 0) {
            return false;
        }
    }
    return true;
}

// A sorted copy of a definition's declarations, for order-insensitive comparison.
struct Declaration {
    std::vector<int32_t> explicitReads, writes, annotates;
    std::vector<std::tuple<std::string, int32_t, int32_t, std::string>> layerRasters;
    std::vector<std::pair<std::string, int32_t>> rasterReads;
    std::vector<std::string> dependencies;
};

Declaration declarationOf(const StageDefinition& d) {
    Declaration out;
    for (int32_t i = 0; i < StageDefinitionAccess::explicitReadCount(d); ++i) {
        out.explicitReads.push_back(StageDefinitionAccess::explicitReadAt(d, i).value());
    }
    for (int32_t i = 0; i < d.writtenLayerCount(); ++i) out.writes.push_back(d.writtenLayerAt(i).value());
    for (int32_t i = 0; i < d.annotatedLayerCount(); ++i) out.annotates.push_back(d.annotatedLayerAt(i).value());
    for (int32_t i = 0; i < d.rasterLayerCount(); ++i) {
        out.layerRasters.emplace_back(d.rasterBindingAt(i), d.rasterLayerAt(i).value(),
                                      static_cast<int32_t>(d.rasterContentAt(i)),
                                      canonicalQueryText(d.rasterQueryAt(i)));
    }
    for (int32_t i = 0; i < d.readRasterCount(); ++i) {
        out.rasterReads.emplace_back(d.readRasterBindingAt(i), d.readRasterAt(i).value());
    }
    for (int32_t i = 0; i < d.explicitDependencyCount(); ++i) out.dependencies.emplace_back(d.explicitDependencyAt(i));
    std::sort(out.explicitReads.begin(), out.explicitReads.end());
    std::sort(out.writes.begin(), out.writes.end());
    std::sort(out.annotates.begin(), out.annotates.end());
    std::sort(out.layerRasters.begin(), out.layerRasters.end());
    std::sort(out.rasterReads.begin(), out.rasterReads.end());
    std::sort(out.dependencies.begin(), out.dependencies.end());
    return out;
}

} // namespace

std::string canonicalQueryText(const ObjectQuery& query) {
    std::string text;
    const auto add = [&text](const char* key, const std::string& value) {
        text += key;
        text += '=';
        text += value;
        text += ';';
    };
    if (query.hasStage()) add("stage", std::to_string(query.stageValue().value()));
    if (query.hasLabel()) add("label", std::to_string(query.labelValue().value()));
    if (query.labelFilterValue() != LabelFilter::Any) {
        add("labelFilter", std::to_string(static_cast<int32_t>(query.labelFilterValue())));
    }
    if (query.attachmentValue() != AttachmentFilter::Any) {
        add("attachment", std::to_string(static_cast<int32_t>(query.attachmentValue())));
    }
    if (query.hasIntersecting()) {
        const Rect64 r = query.intersectingValue();
        add("rect", std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.width) + "," +
                        std::to_string(r.height));
    }
    if (query.hasWithinPolygon()) {
        const Polygon& polygon = query.withinPolygonValue();
        std::string rings = std::to_string(static_cast<int32_t>(query.withinPolygonPredicate()));
        std::vector<Point64> points;
        for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
            points.resize(static_cast<size_t>(polygon.ringPointCount(ring)));
            polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
            rings += polygon.ringIsHole(ring) ? "|h" : "|o";
            for (const Point64& p : points) {
                rings += ":" + std::to_string(p.x) + "," + std::to_string(p.y);
            }
        }
        add("polygon", rings);
    }
    // Sorted by (name, isLowerBound, value); a name's bytes are compared, never its pointer.
    struct Bound {
        std::string name;
        bool lower;
        double value;
    };
    std::vector<Bound> bounds;
    for (int32_t i = 0; i < query.measurementBoundCount(); ++i) {
        const MeasurementBound b = query.measurementBoundAt(i);
        // -0.0 is the bound 0.0: normalised, or it would print as "-0".
        bounds.push_back(Bound{b.name, b.isLowerBound, b.value == 0.0 ? 0.0 : b.value});
    }
    std::sort(bounds.begin(), bounds.end(), [](const Bound& a, const Bound& b) {
        return std::tie(a.name, a.lower, a.value) < std::tie(b.name, b.lower, b.value);
    });
    for (const Bound& b : bounds) {
        // Length-prefixed, so a name holding the separators cannot mimic another bound; the
        // value is printed with every digit a double has.
        char value[40];
        std::snprintf(value, sizeof value, "%.17g", b.value);
        text += "bound=" + std::to_string(b.name.size()) + ":" + b.name + (b.lower ? ",>=," : ",<=,") + value + ";";
    }
    return text;
}

std::string stageRecordJson(const StageDefinition& definition, const Store& store) {
    const Namer namer(definition, store.layers(), store.rasters());
    const StageDefinition& d = definition;

    std::vector<LayerId> explicitReads, writes, annotates;
    for (int32_t i = 0; i < StageDefinitionAccess::explicitReadCount(d); ++i) {
        explicitReads.push_back(StageDefinitionAccess::explicitReadAt(d, i));
    }
    for (int32_t i = 0; i < d.writtenLayerCount(); ++i) writes.push_back(d.writtenLayerAt(i));
    for (int32_t i = 0; i < d.annotatedLayerCount(); ++i) annotates.push_back(d.annotatedLayerAt(i));

    const int32_t pipelineLength = d.pipeline().toJson(nullptr, 0);
    std::string pipelineJson(static_cast<size_t>(pipelineLength) + 1, '\0');
    d.pipeline().toJson(&pipelineJson[0], pipelineLength + 1);
    pipelineJson.resize(static_cast<size_t>(pipelineLength));

    rapidjson::StringBuffer sb;
    Writer w(sb);
    w.StartObject();
    w.Key("stageRecordVersion");
    // A record with neither an object rule nor an import stays version 1, byte for byte.
    w.Int(d.hasObjectRule() ? 3 : d.hasImport() ? 2 : 1);
    w.Key("stage");
    w.String(d.name());
    w.Key("readsLayers");
    writeLayerList(w, namer, explicitReads);
    w.Key("writesLayers");
    writeLayerList(w, namer, writes);
    w.Key("annotatesLayers");
    writeLayerList(w, namer, annotates);
    w.Key("restrictToLayer");
    if (d.hasLayerRestriction()) {
        w.String(namer.layer(d.layerRestriction()));
    } else {
        w.Null();
    }
    w.Key("readsLayersAsRaster");
    w.StartArray();
    for (int32_t i = 0; i < d.rasterLayerCount(); ++i) {
        w.StartObject();
        w.Key("binding");
        w.String(d.rasterBindingAt(i));
        w.Key("layer");
        w.String(namer.layer(d.rasterLayerAt(i)));
        w.Key("content");
        w.String(contentName(d.rasterContentAt(i)));
        writeQuery(w, d, d.rasterQueryAt(i), store);
        w.EndObject();
    }
    w.EndArray();
    w.Key("writesRaster");
    if (d.writesAnyRaster()) {
        w.String(namer.raster(d.writtenRaster()));
    } else {
        w.Null();
    }
    w.Key("readsRasters");
    w.StartArray();
    for (int32_t i = 0; i < d.readRasterCount(); ++i) {
        w.StartObject();
        w.Key("binding");
        w.String(d.readRasterBindingAt(i));
        w.Key("raster");
        w.String(namer.raster(d.readRasterAt(i)));
        w.EndObject();
    }
    w.EndArray();
    w.Key("dependsOn");
    w.StartArray();
    for (int32_t i = 0; i < d.explicitDependencyCount(); ++i) w.String(d.explicitDependencyAt(i));
    w.EndArray();
    w.Key("pipeline");
    if (d.hasObjectRule()) {
        w.Null();
        writeObjectRule(w, namer, d, store);
        w.EndObject();
        return std::string(sb.GetString(), sb.GetSize());
    }
    if (d.hasImport()) {
        w.Null();
        w.Key("import");
        writeImport(w, d);
        w.EndObject();
        return std::string(sb.GetString(), sb.GetSize());
    }
    w.RawValue(pipelineJson.data(), pipelineJson.size(), rapidjson::kObjectType);
    // Operations that may vary between runs, in pipeline order; an unregistered one counts as
    // deterministic. Written only when there are some, so other records stay byte-identical.
    const OperationCatalog& catalog = OperationCatalog::instance();
    std::vector<const char*> nondeterministic;
    for (int32_t i = 0; i < d.pipeline().operationCount(); ++i) {
        const char* operation = d.pipeline().operationName(i);
        if (catalog.isRegistered(operation) && !catalog.isDeterministic(operation)) {
            nondeterministic.push_back(operation);
        }
    }
    if (!nondeterministic.empty()) {
        w.Key("nondeterministicOperations");
        w.StartArray();
        for (const char* operation : nondeterministic) w.String(operation);
        w.EndArray();
    }
    // Where each registered operation's code comes from, in pipeline order, each name once; only
    // non-empty origins, and the key only when there are some. Not part of the declaration.
    std::vector<std::pair<const char*, const char*>> origins;
    for (int32_t i = 0; i < d.pipeline().operationCount(); ++i) {
        const char* operation = d.pipeline().operationName(i);
        if (!catalog.isRegistered(operation)) continue;
        const char* origin = catalog.origin(operation);
        if (origin[0] == '\0') continue;
        bool seen = false;
        for (const auto& entry : origins) seen = seen || std::strcmp(entry.first, operation) == 0;
        if (!seen) origins.emplace_back(operation, origin);
    }
    if (!origins.empty()) {
        w.Key("operationOrigins");
        w.StartObject();
        for (const auto& entry : origins) {
            w.Key(entry.first);
            w.String(entry.second);
        }
        w.EndObject();
    }
    w.EndObject();
    return std::string(sb.GetString(), sb.GetSize());
}

StageDefinition stageFromRecord(const char* json, const Store& store) {
    const LayerRegistry& layers = store.layers();
    const RasterRegistry& rasters = store.rasters();
    if (json == nullptr) {
        fail("the JSON text is null");
    }
    try {
        rapidjson::Document doc;
        // Full precision: a query bound is written at full precision and compared as
        // text (canonicalQueryText), so it must read back bit for bit.
        doc.Parse<rapidjson::kParseFullPrecisionFlag | rapidjson::kParseIterativeFlag>(json);
        if (doc.HasParseError()) {
            fail(std::string("the JSON does not parse: ") + rapidjson::GetParseError_En(doc.GetParseError()) +
                 " (offset " + std::to_string(doc.GetErrorOffset()) + ")");
        }
        if (!doc.IsObject()) {
            fail("the JSON is not an object");
        }
        const rapidjson::Value& version = member(doc, "stageRecordVersion", "the record");
        if (!version.IsInt() || version.GetInt() < 1 || version.GetInt() > 3) {
            fail("stageRecordVersion is not 1, 2 or 3");
        }
        StageDefinition def(stringOf(member(doc, "stage", "the record"), "'stage'").c_str());

        for (const rapidjson::Value& v : arrayMember(doc, "readsLayers").GetArray()) {
            def.readsLayer(layerNamed(layers, stringOf(v, "a 'readsLayers' entry")));
        }
        for (const rapidjson::Value& v : arrayMember(doc, "writesLayers").GetArray()) {
            def.writesLayer(layerNamed(layers, stringOf(v, "a 'writesLayers' entry")));
        }
        for (const rapidjson::Value& v : arrayMember(doc, "annotatesLayers").GetArray()) {
            def.annotatesLayer(layerNamed(layers, stringOf(v, "an 'annotatesLayers' entry")));
        }
        const rapidjson::Value& restriction = member(doc, "restrictToLayer", "the record");
        if (!restriction.IsNull()) {
            def.restrictToLayer(layerNamed(layers, stringOf(restriction, "'restrictToLayer'")));
        }
        for (const rapidjson::Value& v : arrayMember(doc, "readsLayersAsRaster").GetArray()) {
            if (!v.IsObject()) {
                fail("a 'readsLayersAsRaster' entry is not an object");
            }
            const std::string binding = stringOf(member(v, "binding", "a 'readsLayersAsRaster' entry"), "'binding'");
            const std::string layer = stringOf(member(v, "layer", "a 'readsLayersAsRaster' entry"), "'layer'");
            const std::string contentText = stringOf(member(v, "content", "a 'readsLayersAsRaster' entry"), "'content'");
            LayerRasterContent content;
            if (!contentFromName(contentText, content)) {
                fail("'" + contentText + "' is not a layer-raster content");
            }
            def.readsLayerAsRaster(binding.c_str(), readQuery(v, layerNamed(layers, layer), store), content);
        }
        const rapidjson::Value& written = member(doc, "writesRaster", "the record");
        if (!written.IsNull()) {
            def.writesRaster(rasterNamed(rasters, stringOf(written, "'writesRaster'")));
        }
        for (const rapidjson::Value& v : arrayMember(doc, "readsRasters").GetArray()) {
            if (!v.IsObject()) {
                fail("a 'readsRasters' entry is not an object");
            }
            const std::string binding = stringOf(member(v, "binding", "a 'readsRasters' entry"), "'binding'");
            const std::string raster = stringOf(member(v, "raster", "a 'readsRasters' entry"), "'raster'");
            def.readsRaster(binding.c_str(), rasterNamed(rasters, raster));
        }
        for (const rapidjson::Value& v : arrayMember(doc, "dependsOn").GetArray()) {
            def.dependsOn(stringOf(v, "a 'dependsOn' entry").c_str());
        }
        const rapidjson::Value& pipeline = member(doc, "pipeline", "the record");
        if (version.GetInt() == 2) {
            readImport(member(doc, "import", "the record"), def);
            if (!pipeline.IsNull()) {
                fail("'pipeline' of an import record is not null");
            }
            return def;
        }
        if (version.GetInt() == 3) {
            readObjectRule(doc, store, def);
            if (!pipeline.IsNull()) {
                fail("'pipeline' of an object stage's record is not null");
            }
            return def;
        }
        if (!pipeline.IsObject()) {
            fail("'pipeline' is not an object");
        }
        rapidjson::StringBuffer sb;
        Writer w(sb);
        pipeline.Accept(w);
        def.pipeline(PipelineSpec::fromJson(sb.GetString()));
        return def;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        throw InternalError("stage record: reading failed", context);
    }
}

void checkImportJson(const char* json) {
    rapidjson::Document doc;
    doc.Parse<rapidjson::kParseIterativeFlag>(json);
    if (doc.HasParseError()) {
        fail("the import does not parse");
    }
    StageDefinition unused("import");
    readImport(doc, unused);
}

void objectRuleFromJson(const char* json, StageDefinition& definition) {
    rapidjson::Document doc;
    doc.Parse<rapidjson::kParseFullPrecisionFlag | rapidjson::kParseIterativeFlag>(json);
    if (doc.HasParseError()) {
        fail("the object rule does not parse");
    }
    readRule(doc, definition);
}

bool sameDeclaration(const StageDefinition& a, const StageDefinition& b) {
    if (std::strcmp(a.name(), b.name()) != 0 || !a.pipeline().equals(b.pipeline()) || !sameImport(a, b) ||
        !sameObjectRule(a, b)) {
        return false;
    }
    if (a.hasLayerRestriction() != b.hasLayerRestriction() ||
        (a.hasLayerRestriction() && a.layerRestriction() != b.layerRestriction())) {
        return false;
    }
    if (a.writesAnyRaster() != b.writesAnyRaster() || (a.writesAnyRaster() && a.writtenRaster() != b.writtenRaster())) {
        return false;
    }
    const Declaration x = declarationOf(a);
    const Declaration y = declarationOf(b);
    return x.explicitReads == y.explicitReads && x.writes == y.writes && x.annotates == y.annotates &&
           x.layerRasters == y.layerRasters && x.rasterReads == y.rasterReads && x.dependencies == y.dependencies;
}

} // namespace slideio::processor::detail
