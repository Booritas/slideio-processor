// Requirements: UR-STG-2, UR-STG-3, UR-STG-4, UR-STG-10, UR-IMG-5, UR-RES-11, UR-RES-20, UR-SEG-11, UR-STG-13
#include "workspace/support/test_slide.hpp"

#include <workspace/detail/stage_record.hpp>

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/types.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>

#include <gtest/gtest.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <filesystem>
#include <functional>
#include <limits>
#include <string>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace {

// A store in a temporary directory holding the layers and rasters the tests name.
struct Fixture {
    Fixture() {
        std::filesystem::create_directories(dir.path());
        const std::string path = (dir.path() / "test.store").u8string();
        store = Store::open(path.c_str(), OpenMode::CreateNew, Configuration::defaults());
        LayerRegistry& l = store->layers();
        tissue = l.declareSemantic("tissue", l.pixelLayer());
        nests = l.declareSemantic("nests_coarse", l.pixelLayer());
        nuclei = l.declareSemantic("nuclei", tissue);
        cells = l.declareSemantic("cells", tissue);
        probability = store->rasters().declare(RasterDeclaration("probability", DataType::Float32, 1));
        outMap = store->rasters().declare(RasterDeclaration("out_map", DataType::Byte, 1));
    }
    ~Fixture() { store->close(); }

    TempDirectory dir;
    StorePtr store;
    LayerId tissue, nests, nuclei, cells;
    RasterId probability, outMap;
};

PipelineSpec sampleSpec() {
    OperationParameters p;
    p.setDouble("sigma", 1.5).setString("targetLayer", "nuclei");
    PipelineSpec spec;
    spec.analysisLevel(1).operation("pixel.blur", p);
    return spec;
}

StageDefinition fullDefinition(const Fixture& f) {
    StageDefinition def("nuclei");
    def.readsLayer(f.cells)
        .writesLayer(f.nuclei)
        .annotatesLayer(f.cells)
        .dependsOn("background")
        .pipeline(sampleSpec())
        .writesRaster(f.outMap)
        .readsRaster("prob", f.probability)
        .readsLayerAsRaster("coarse", f.nests, LayerRasterContent::ObjectAnchor)
        .restrictToLayer(f.tissue);
    return def;
}

std::string messageOf(const std::function<void()>& call) {
    try {
        call();
    } catch (const std::exception& e) {
        return e.what();
    }
    return std::string();
}

bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const size_t at = text.find(from);
    if (at != std::string::npos) text.replace(at, from.size(), to);
    return text;
}

} // namespace

TEST(StageDefinition, AccessorsReflectDeclarations) {
    Fixture f;
    StageDefinition def = fullDefinition(f);
    EXPECT_STREQ(def.name(), "nuclei");
    EXPECT_TRUE(def.pipeline().equals(sampleSpec()));

    ASSERT_EQ(def.writtenLayerCount(), 1);
    EXPECT_EQ(def.writtenLayerAt(0), f.nuclei);
    ASSERT_EQ(def.annotatedLayerCount(), 1);
    EXPECT_EQ(def.annotatedLayerAt(0), f.cells);

    // cells (explicit and annotated), nests_coarse (raster read), tissue (restriction): each once, in order.
    ASSERT_EQ(def.readLayerCount(), 3);
    EXPECT_EQ(def.readLayerAt(0), f.cells);
    EXPECT_EQ(def.readLayerAt(1), f.nests);
    EXPECT_EQ(def.readLayerAt(2), f.tissue);

    EXPECT_TRUE(def.writesAnyRaster());
    EXPECT_EQ(def.writtenRaster(), f.outMap);
    ASSERT_EQ(def.readRasterCount(), 1);
    EXPECT_STREQ(def.readRasterBindingAt(0), "prob");
    EXPECT_EQ(def.readRasterAt(0), f.probability);

    ASSERT_EQ(def.rasterLayerCount(), 1);
    EXPECT_STREQ(def.rasterBindingAt(0), "coarse");
    EXPECT_EQ(def.rasterLayerAt(0), f.nests);
    EXPECT_EQ(def.rasterContentAt(0), LayerRasterContent::ObjectAnchor);

    ASSERT_EQ(def.explicitDependencyCount(), 1);
    EXPECT_STREQ(def.explicitDependencyAt(0), "background");
    EXPECT_TRUE(def.hasLayerRestriction());
    EXPECT_EQ(def.layerRestriction(), f.tissue);

    EXPECT_THROW(def.readLayerAt(3), InvalidArgumentError);
    EXPECT_THROW(def.writtenLayerAt(-1), InvalidArgumentError);
}

TEST(StageDefinition, ImpliedReadsAppearOnceAndNeverAsWrites) {
    Fixture f;
    StageDefinition annotator("a");
    annotator.annotatesLayer(f.cells);
    EXPECT_EQ(annotator.readLayerCount(), 1);
    EXPECT_EQ(annotator.writtenLayerCount(), 0);

    StageDefinition restricted("b");
    restricted.restrictToLayer(f.tissue);
    EXPECT_EQ(restricted.readLayerCount(), 1);
    EXPECT_EQ(restricted.writtenLayerCount(), 0);

    StageDefinition raster("c");
    raster.readsLayerAsRaster("m", f.nests, LayerRasterContent::Membership);
    EXPECT_EQ(raster.readLayerCount(), 1);
    EXPECT_EQ(raster.writtenLayerCount(), 0);

    StageDefinition empty("d");
    EXPECT_FALSE(empty.hasLayerRestriction());
    EXPECT_FALSE(empty.writesAnyRaster());
    EXPECT_EQ(empty.readLayerCount(), 0);
}

TEST(StageDefinition, SecondWrittenRasterRefused) {
    Fixture f;
    StageDefinition def("s");
    def.writesRaster(f.outMap);
    EXPECT_THROW(def.writesRaster(f.probability), InvalidArgumentError);
    EXPECT_EQ(def.writtenRaster(), f.outMap);
}

TEST(StageDefinition, BindingNameNamesOneInput) {
    Fixture f;
    StageDefinition def("s");
    def.readsRaster("prob", f.probability).readsLayerAsRaster("coarse", f.nests, LayerRasterContent::Label);
    // An exact repeat is a no-op.
    def.readsRaster("prob", f.probability).readsLayerAsRaster("coarse", f.nests, LayerRasterContent::Label);
    EXPECT_EQ(def.readRasterCount(), 1);
    EXPECT_EQ(def.rasterLayerCount(), 1);

    // The same name for another target, in either list, is refused and names both.
    const std::string message = messageOf([&] { def.readsRaster("prob", f.outMap); });
    EXPECT_NE(message.find("'s'"), std::string::npos);
    EXPECT_NE(message.find("'prob'"), std::string::npos);
    EXPECT_THROW(def.readsLayerAsRaster("coarse", f.nests, LayerRasterContent::Membership), InvalidArgumentError);
    EXPECT_THROW(def.readsLayerAsRaster("coarse", f.tissue, LayerRasterContent::Label), InvalidArgumentError);
    EXPECT_THROW(def.readsLayerAsRaster("prob", f.nests, LayerRasterContent::Label), InvalidArgumentError);
    EXPECT_THROW(def.readsRaster("coarse", f.probability), InvalidArgumentError);
    EXPECT_EQ(def.readRasterCount(), 1);
    EXPECT_EQ(def.rasterLayerCount(), 1);
    EXPECT_EQ(def.readLayerCount(), 1);
}

TEST(StageDefinition, NullOrEmptyNamesRefused) {
    EXPECT_THROW(StageDefinition(nullptr), InvalidArgumentError);
    EXPECT_THROW(StageDefinition(""), InvalidArgumentError);
    StageDefinition def("s");
    EXPECT_THROW(def.dependsOn(nullptr), InvalidArgumentError);
    EXPECT_THROW(def.readsRaster("", RasterId(1)), InvalidArgumentError);
    EXPECT_THROW(def.readsLayerAsRaster(nullptr, LayerId(1), LayerRasterContent::Label), InvalidArgumentError);
}

TEST(StageDefinition, CopyIsIndependent) {
    Fixture f;
    StageDefinition original = fullDefinition(f);
    StageDefinition copy(original);
    copy.writesLayer(f.cells).dependsOn("other").restrictToLayer(f.nests);
    EXPECT_EQ(original.writtenLayerCount(), 1);
    EXPECT_EQ(original.explicitDependencyCount(), 1);
    EXPECT_EQ(original.layerRestriction(), f.tissue);
    EXPECT_EQ(copy.writtenLayerCount(), 2);

    StageDefinition assigned("x");
    assigned = original;
    assigned.dependsOn("another");
    EXPECT_EQ(original.explicitDependencyCount(), 1);
    EXPECT_EQ(assigned.explicitDependencyCount(), 2);
    EXPECT_STREQ(assigned.name(), "nuclei");
    EXPECT_TRUE(detail::sameDeclaration(original, StageDefinition(original)));
}

TEST(StageRecord, RoundTripsEveryField) {
    Fixture f;
    const StageDefinition def = fullDefinition(f);
    const std::string json = detail::stageRecordJson(def, *f.store);

    rapidjson::Document doc;
    doc.Parse(json.c_str());
    ASSERT_FALSE(doc.HasParseError());
    EXPECT_EQ(doc["stageRecordVersion"].GetInt(), 1);
    EXPECT_STREQ(doc["stage"].GetString(), "nuclei");
    ASSERT_EQ(doc["writesLayers"].Size(), 1u);
    EXPECT_STREQ(doc["writesLayers"][0].GetString(), "nuclei");
    EXPECT_STREQ(doc["restrictToLayer"].GetString(), "tissue");
    EXPECT_STREQ(doc["writesRaster"].GetString(), "out_map");
    EXPECT_STREQ(doc["readsLayersAsRaster"][0]["content"].GetString(), "ObjectAnchor");
    EXPECT_STREQ(doc["readsRasters"][0]["raster"].GetString(), "probability");
    ASSERT_TRUE(doc["pipeline"].IsObject());
    EXPECT_STREQ(doc["dependsOn"][0].GetString(), "background");
    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> w(sb);
    doc["pipeline"].Accept(w);
    EXPECT_TRUE(PipelineSpec::fromJson(sb.GetString()).equals(sampleSpec()));

    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    EXPECT_TRUE(detail::sameDeclaration(def, back));
    EXPECT_EQ(detail::stageRecordJson(back, *f.store), json);
}

TEST(StageRecord, EmptyDefinitionRoundTrips) {
    Fixture f;
    const StageDefinition def("bare");
    const std::string json = detail::stageRecordJson(def, *f.store);
    EXPECT_TRUE(contains(json, "\"writesRaster\":null"));
    EXPECT_TRUE(contains(json, "\"restrictToLayer\":null"));
    EXPECT_TRUE(detail::sameDeclaration(
        def, detail::stageFromRecord(json.c_str(), *f.store)));
}

TEST(StageRecord, ImpliedReadsAreNotRecorded) {
    Fixture f;
    StageDefinition def("s");
    def.restrictToLayer(f.tissue);
    const std::string json = detail::stageRecordJson(def, *f.store);
    EXPECT_TRUE(contains(json, "\"readsLayers\":[]")) << json;
    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    EXPECT_EQ(back.readLayerCount(), 1);
}

TEST(StageRecord, UnknownIdOnWriteNamesTheStage) {
    Fixture f;
    StageDefinition def("mystage");
    def.writesLayer(LayerId(999));
    const std::string message =
        messageOf([&] { detail::stageRecordJson(def, *f.store); });
    EXPECT_TRUE(contains(message, "mystage")) << message;
    StageDefinition rasterDef("rasterstage");
    rasterDef.writesRaster(RasterId(999));
    EXPECT_THROW(detail::stageRecordJson(rasterDef, *f.store),
                 InvalidArgumentError);
}

TEST(StageRecord, UnknownNameOnLoadIsInvalidArgument) {
    Fixture f;
    const std::string json =
        detail::stageRecordJson(fullDefinition(f), *f.store);
    const std::string badLayer =
        replaced(json, "\"writesLayers\":[\"nuclei\"]", "\"writesLayers\":[\"ghost_layer\"]");
    const std::string m1 = messageOf(
        [&] { detail::stageFromRecord(badLayer.c_str(), *f.store); });
    EXPECT_TRUE(contains(m1, "ghost_layer")) << m1;
    EXPECT_THROW(detail::stageFromRecord(badLayer.c_str(), *f.store),
                 InvalidArgumentError);
    const std::string badRaster = replaced(json, "\"raster\":\"probability\"", "\"raster\":\"ghost_raster\"");
    const std::string m2 = messageOf(
        [&] { detail::stageFromRecord(badRaster.c_str(), *f.store); });
    EXPECT_TRUE(contains(m2, "ghost_raster")) << m2;
}

TEST(StageRecord, WrongVersionIsInvalidArgument) {
    Fixture f;
    const std::string json =
        detail::stageRecordJson(fullDefinition(f), *f.store);
    const std::string v2 = replaced(json, "\"stageRecordVersion\":1", "\"stageRecordVersion\":2");
    EXPECT_THROW(detail::stageFromRecord(v2.c_str(), *f.store),
                 InvalidArgumentError);
}

TEST(StageRecord, MalformedTextIsInvalidArgument) {
    Fixture f;
    const Store& s = *f.store;
    EXPECT_THROW(detail::stageFromRecord(nullptr, s), InvalidArgumentError);
    EXPECT_THROW(detail::stageFromRecord("{not json", s), InvalidArgumentError);
    EXPECT_THROW(detail::stageFromRecord("[]", s), InvalidArgumentError);
    EXPECT_THROW(detail::stageFromRecord("{\"stageRecordVersion\":1}", s), InvalidArgumentError);
    const std::string json = detail::stageRecordJson(fullDefinition(f), s);
    const std::string badContent = replaced(json, "ObjectAnchor", "Bogus");
    EXPECT_THROW(detail::stageFromRecord(badContent.c_str(), s), InvalidArgumentError);
}

TEST(StageRecord, SameDeclarationIgnoresListOrderAndJsonFormatting) {
    Fixture f;
    StageDefinition ab("s");
    ab.readsLayer(f.tissue).readsLayer(f.cells).dependsOn("x").dependsOn("y");
    StageDefinition ba("s");
    ba.readsLayer(f.cells).readsLayer(f.tissue).dependsOn("y").dependsOn("x");
    EXPECT_TRUE(detail::sameDeclaration(ab, ba));

    StageDefinition restrictedA("s");
    restrictedA.restrictToLayer(f.tissue);
    StageDefinition restrictedB("s");
    restrictedB.restrictToLayer(f.cells);
    EXPECT_FALSE(detail::sameDeclaration(restrictedA, restrictedB));
    EXPECT_FALSE(detail::sameDeclaration(restrictedA, StageDefinition("s")));

    // An explicit read that another declaration also implies is still a different declaration.
    StageDefinition explicitAndRestricted("s");
    explicitAndRestricted.readsLayer(f.tissue).restrictToLayer(f.tissue);
    EXPECT_FALSE(detail::sameDeclaration(explicitAndRestricted, restrictedA));

    // A record reformatted with whitespace loads to the same declaration.
    const StageDefinition def = fullDefinition(f);
    const std::string json = detail::stageRecordJson(def, *f.store);
    const std::string spaced = replaced(replaced(json, ",\"stage\"", " ,\n \"stage\""),
                                        "{\"stageRecordVersion\"", "{ \"stageRecordVersion\"");
    EXPECT_NE(spaced, json);
    EXPECT_TRUE(detail::sameDeclaration(
        def, detail::stageFromRecord(spaced.c_str(), *f.store)));
}

TEST(StageRecord, SameDeclarationComparesEveryField) {
    Fixture f;
    const StageDefinition base = fullDefinition(f);
    auto same = [&](const std::function<void(StageDefinition&)>& change) {
        StageDefinition d = base;
        change(d);
        return detail::sameDeclaration(base, d);
    };
    EXPECT_TRUE(same([](StageDefinition&) {}));
    EXPECT_FALSE(same([&](StageDefinition& d) { d.writesLayer(f.cells); }));
    EXPECT_FALSE(same([&](StageDefinition& d) { d.annotatesLayer(f.tissue); }));
    EXPECT_FALSE(same([&](StageDefinition& d) { d.dependsOn("z"); }));
    EXPECT_FALSE(same([&](StageDefinition& d) { d.readsRaster("other", f.probability); }));
    EXPECT_FALSE(same([&](StageDefinition& d) {
        d.readsLayerAsRaster("fine", f.nests, LayerRasterContent::Label);
    }));
    EXPECT_FALSE(same([&](StageDefinition& d) { d.pipeline(PipelineSpec()); }));
    EXPECT_FALSE(detail::sameDeclaration(StageDefinition("a"), StageDefinition("b")));
}

TEST(StageDefinition, ReplacedRestrictionIsNoLongerRead) {
    Fixture f;
    StageDefinition def("s");
    def.restrictToLayer(f.tissue).restrictToLayer(f.cells);
    ASSERT_EQ(def.readLayerCount(), 1);
    EXPECT_EQ(def.readLayerAt(0), f.cells);

    // A layer that is also read another way stays read, in its first-declaration place.
    StageDefinition kept("k");
    kept.readsLayer(f.tissue).restrictToLayer(f.tissue).restrictToLayer(f.cells);
    ASSERT_EQ(kept.readLayerCount(), 2);
    EXPECT_EQ(kept.readLayerAt(0), f.tissue);
    EXPECT_EQ(kept.readLayerAt(1), f.cells);

    // Reads agree with those of the definition rebuilt from its record.
    const std::string json = detail::stageRecordJson(def, *f.store);
    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    ASSERT_EQ(back.readLayerCount(), 1);
    EXPECT_EQ(back.readLayerAt(0), f.cells);
}

TEST(StageRecord, MalformedPipelineIsInvalidArgument) {
    Fixture f;
    const Store& s = *f.store;
    const std::string json = detail::stageRecordJson(StageDefinition("s"), s);
    const size_t at = json.find("\"pipeline\":");
    ASSERT_NE(at, std::string::npos);
    const std::string head = json.substr(0, at);
    EXPECT_THROW(detail::stageFromRecord((head + "\"pipeline\":[]}").c_str(), s), InvalidArgumentError);
    EXPECT_THROW(detail::stageFromRecord((head + "\"pipeline\":{\"specVersion\":7}}").c_str(), s),
                 InvalidArgumentError);
    EXPECT_THROW(detail::stageFromRecord(head.substr(0, head.size() - 1).append("}").c_str(), s),
                 InvalidArgumentError);
}

TEST(StageDefinition, LayerRasterQueryIsKeptAndReadBack) {
    Fixture f;
    StageDefinition def("s");
    ObjectQuery q;
    q.layer(f.nuclei).measurementAtMost("compactness", 0.7).measurementAtLeast("area", 40.0);
    def.readsLayerAsRaster("clumps", q, LayerRasterContent::ObjectAnchor);
    ASSERT_EQ(def.rasterLayerCount(), 1);
    EXPECT_EQ(def.rasterLayerAt(0), f.nuclei);
    EXPECT_EQ(def.rasterQueryAt(0).measurementBoundCount(), 2);
    EXPECT_EQ(def.readLayerCount(), 1); // the implied read, as today
}

TEST(StageDefinition, LayerRasterQueryRefusesLimitInFlightAndNoLayer) {
    Fixture f;
    StageDefinition def("s");
    const auto message = [&](const ObjectQuery& q) {
        return messageOf([&] { def.readsLayerAsRaster("clumps", q, LayerRasterContent::Label); });
    };
    ObjectQuery noLayer;
    noLayer.measurementAtLeast("area", 1.0);
    ObjectQuery limited;
    limited.layer(f.nuclei).limit(5);
    ObjectQuery inFlight;
    inFlight.layer(f.nuclei).visibility(StageVisibility::IncludeInFlight);
    EXPECT_NE(message(noLayer).find("clumps"), std::string::npos);
    EXPECT_NE(message(noLayer).find("no layer"), std::string::npos);
    EXPECT_NE(message(limited).find("clumps"), std::string::npos);
    EXPECT_NE(message(limited).find("limit"), std::string::npos);
    EXPECT_NE(message(inFlight).find("clumps"), std::string::npos);
    EXPECT_NE(message(inFlight).find("IncludeInFlight"), std::string::npos);
    EXPECT_THROW(def.readsLayerAsRaster("clumps", noLayer, LayerRasterContent::Label), InvalidArgumentError);
    EXPECT_THROW(def.readsLayerAsRaster("clumps", limited, LayerRasterContent::Label), InvalidArgumentError);
    EXPECT_THROW(def.readsLayerAsRaster("clumps", inFlight, LayerRasterContent::Label), InvalidArgumentError);
    EXPECT_EQ(def.rasterLayerCount(), 0);
}

TEST(StageDefinition, PlainLayerRasterIsTheUnfilteredQuery) {
    Fixture f;
    StageDefinition def("s");
    def.readsLayerAsRaster("coarse", f.nests, LayerRasterContent::Label);
    ASSERT_EQ(def.rasterLayerCount(), 1);
    EXPECT_TRUE(def.rasterQueryAt(0).hasLayer());
    EXPECT_EQ(def.rasterQueryAt(0).layerValue(), f.nests);
    EXPECT_EQ(def.rasterQueryAt(0).measurementBoundCount(), 0);
    EXPECT_THROW(def.rasterQueryAt(1), InvalidArgumentError);
}

TEST(StageRecord, SameDeclarationSeesTheQuery) {
    Fixture f;
    const auto define = [&](const ObjectQuery& q) {
        StageDefinition def("s");
        def.readsLayerAsRaster("clumps", q, LayerRasterContent::Label);
        return def;
    };
    ObjectQuery base;
    base.layer(f.nuclei).measurementAtMost("compactness", 0.7).measurementAtLeast("area", 40.0);
    ObjectQuery reordered;
    reordered.layer(f.nuclei).measurementAtLeast("area", 40.0).measurementAtMost("compactness", 0.7);
    ObjectQuery otherValue;
    otherValue.layer(f.nuclei).measurementAtMost("compactness", 0.8).measurementAtLeast("area", 40.0);
    ObjectQuery attached;
    attached.layer(f.nuclei).attachment(AttachmentFilter::AttachedOnly);

    EXPECT_TRUE(detail::sameDeclaration(define(base), define(reordered)));
    EXPECT_FALSE(detail::sameDeclaration(define(base), define(otherValue)));
    EXPECT_FALSE(detail::sameDeclaration(define(base), define(ObjectQuery().layer(f.nuclei))));
    EXPECT_FALSE(detail::sameDeclaration(define(attached), define(ObjectQuery().layer(f.nuclei))));
    EXPECT_TRUE(detail::canonicalQueryText(ObjectQuery().layer(f.nuclei)).empty());
    // A different layer with the same filters is a different declaration.
    ObjectQuery otherLayer;
    otherLayer.layer(f.cells).measurementAtMost("compactness", 0.7).measurementAtLeast("area", 40.0);
    EXPECT_FALSE(detail::sameDeclaration(define(base), define(otherLayer)));
    // -0.0 and 0.0 are the same bound, in the canonical text and in the record.
    ObjectQuery negativeZero;
    negativeZero.layer(f.nuclei).measurementAtLeast("area", -0.0);
    ObjectQuery zero;
    zero.layer(f.nuclei).measurementAtLeast("area", 0.0);
    EXPECT_EQ(detail::canonicalQueryText(negativeZero), detail::canonicalQueryText(zero));
    EXPECT_TRUE(detail::sameDeclaration(define(negativeZero), define(zero)));
    EXPECT_EQ(detail::stageRecordJson(define(negativeZero), *f.store), detail::stageRecordJson(define(zero), *f.store));
}

TEST(StageRecord, QueryRoundTripsEveryFilter) {
    Fixture f;
    const StageId stage = f.store->stageStateWriter().declare("nuclei_raw", "{}");
    const LabelId label = f.store->vocabulary().addLocal("tumour");
    Polygon polygon;
    const Point64 outer[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    const Point64 hole[] = {{20, 20}, {40, 20}, {40, 40}};
    polygon.addRing(outer, 4, false);
    polygon.addRing(hole, 3, true);
    ObjectQuery query;
    query.layer(f.nests)
        .stage(stage)
        .label(label)
        .labelFilter(LabelFilter::LabelledOnly)
        .attachment(AttachmentFilter::UnattachedOnly)
        .intersecting(Rect64{5, 6, 70, 80})
        .withinPolygon(polygon, SpatialPredicate::ContainedBy)
        .measurementAtLeast("area", 40.0)
        .measurementAtLeast("area", 50.0)
        .measurementAtMost("compactness", 0.7);
    StageDefinition def("refine");
    def.readsLayerAsRaster("filtered", query, LayerRasterContent::Membership);

    const std::string json = detail::stageRecordJson(def, *f.store);
    EXPECT_TRUE(contains(json, "\"query\":{")) << json;
    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    EXPECT_TRUE(detail::sameDeclaration(def, back));
    EXPECT_EQ(detail::stageRecordJson(back, *f.store), json);

    const ObjectQuery& q = back.rasterQueryAt(0);
    EXPECT_EQ(q.layerValue(), f.nests);
    EXPECT_EQ(q.stageValue(), stage);
    EXPECT_EQ(q.labelValue(), label);
    EXPECT_EQ(q.labelFilterValue(), LabelFilter::LabelledOnly);
    EXPECT_EQ(q.attachmentValue(), AttachmentFilter::UnattachedOnly);
    EXPECT_EQ(q.intersectingValue(), (Rect64{5, 6, 70, 80}));
    ASSERT_TRUE(q.hasWithinPolygon());
    EXPECT_EQ(q.withinPolygonPredicate(), SpatialPredicate::ContainedBy);
    EXPECT_EQ(q.withinPolygonValue().ringCount(), 2);
    EXPECT_TRUE(q.withinPolygonValue().ringIsHole(1));
    ASSERT_EQ(q.measurementBoundCount(), 3);
    EXPECT_EQ(q.measurementBoundAt(0).value, 40.0);
    EXPECT_EQ(q.measurementBoundAt(1).value, 50.0);
    EXPECT_FALSE(q.measurementBoundAt(2).isLowerBound);
}

// A bound the shortest round-trip text spells with 17 significant digits comes
// back bit for bit: the record is parsed at full precision, as it is written.
TEST(StageRecord, QueryBoundKeepsEveryDoubleBit) {
    Fixture f;
    const double bound = 0.9999999999999999;  // the double below 1.0
    ASSERT_NE(bound, 1.0);
    StageDefinition def("refine");
    def.readsLayerAsRaster("filtered", ObjectQuery().layer(f.nests).measurementAtMost("compactness", bound),
                           LayerRasterContent::Membership);
    const std::string json = detail::stageRecordJson(def, *f.store);
    EXPECT_TRUE(contains(json, "0.9999999999999999")) << json;
    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    ASSERT_EQ(back.rasterQueryAt(0).measurementBoundCount(), 1);
    EXPECT_EQ(back.rasterQueryAt(0).measurementBoundAt(0).value, bound);
    EXPECT_TRUE(detail::sameDeclaration(def, back));
    EXPECT_EQ(detail::stageRecordJson(back, *f.store), json);
}

TEST(StageRecord, RecordWithoutQueryIsByteIdenticalToBefore) {
    Fixture f;
    StageDefinition def = fullDefinition(f);
    def.readsLayerAsRaster("plain", ObjectQuery().layer(f.cells), LayerRasterContent::Label);
    const std::string json = detail::stageRecordJson(def, *f.store);
    EXPECT_FALSE(contains(json, "query")) << json;
    const StageDefinition back = detail::stageFromRecord(json.c_str(), *f.store);
    EXPECT_TRUE(detail::sameDeclaration(def, back));
    EXPECT_EQ(detail::stageRecordJson(back, *f.store), json);
}

TEST(StageRecord, UnknownNamesInQueryAreInvalidArgument) {
    Fixture f;
    const StageId stage = f.store->stageStateWriter().declare("nuclei_raw", "{}");
    const LabelId label = f.store->vocabulary().addLocal("tumour");
    StageDefinition def("refine");
    def.readsLayerAsRaster("filtered", ObjectQuery().layer(f.nests).stage(stage).label(label),
                           LayerRasterContent::Membership);
    const std::string json = detail::stageRecordJson(def, *f.store);
    const std::string badStage = replaced(json, "nuclei_raw", "ghost_stage");
    const std::string m1 = messageOf([&] { detail::stageFromRecord(badStage.c_str(), *f.store); });
    EXPECT_TRUE(contains(m1, "ghost_stage")) << m1;
    EXPECT_THROW(detail::stageFromRecord(badStage.c_str(), *f.store), InvalidArgumentError);
    const std::string badLabel = replaced(json, "tumour", "ghost_label");
    const std::string m2 = messageOf([&] { detail::stageFromRecord(badLabel.c_str(), *f.store); });
    EXPECT_TRUE(contains(m2, "ghost_label")) << m2;
}

TEST(StageRecord, QueryWithEveryKeyAbsentEqualsThePlainBinding) {
    Fixture f;
    StageDefinition plain("s");
    plain.readsLayerAsRaster("b", f.nests, LayerRasterContent::Label);
    std::string json = detail::stageRecordJson(plain, *f.store);
    json = replaced(json, "\"content\":\"Label\"", "\"content\":\"Label\",\"query\":{}");
    EXPECT_TRUE(detail::sameDeclaration(plain, detail::stageFromRecord(json.c_str(), *f.store)));
}

TEST(StageDefinition, LayerRasterQueryRefusesNonFiniteBound) {
    Fixture f;
    for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        StageDefinition def("s");
        const std::string message = messageOf([&] {
            def.readsLayerAsRaster("b", ObjectQuery().layer(f.nests).measurementAtLeast("area", bad),
                                   LayerRasterContent::Label);
        });
        EXPECT_TRUE(contains(message, "'b'")) << message;
        EXPECT_TRUE(contains(message, "'area'")) << message;
        EXPECT_EQ(def.rasterLayerCount(), 0);
    }
}

TEST(StageDefinition, ImportAccessorsAndDefaults) {
    StageDefinition def("import");
    EXPECT_FALSE(def.hasImport());
    EXPECT_THROW(def.importKind(), InvalidArgumentError);
    EXPECT_THROW(def.importPath(), InvalidArgumentError);
    EXPECT_EQ(def.importPolicyValue(), ImportPolicy::Strict);
    EXPECT_EQ(def.labelValueCount(), 0);

    std::string path = "masks/nuclei.tif";
    EXPECT_EQ(&def.importsFile(ImportKind::LabelMask, path.c_str()), &def);
    path = "changed";
    EXPECT_TRUE(def.hasImport());
    EXPECT_EQ(def.importKind(), ImportKind::LabelMask);
    EXPECT_STREQ(def.importPath(), "masks/nuclei.tif");
    EXPECT_EQ(def.importPolicyValue(), ImportPolicy::Strict);
    EXPECT_TRUE(def.pipeline().equals(PipelineSpec()));

    // Ascending by value whatever the call order; the same value twice keeps the last label.
    def.importPolicy(ImportPolicy::Permissive).labelValue(10, "stroma").labelValue(-1, "ignore");
    def.labelValue(2, "immune").labelValue(10, "tumour");
    EXPECT_EQ(def.importPolicyValue(), ImportPolicy::Permissive);
    ASSERT_EQ(def.labelValueCount(), 3);
    EXPECT_EQ(def.labelValueAt(0), -1);
    EXPECT_STREQ(def.labelNameAt(0), "ignore");
    EXPECT_EQ(def.labelValueAt(1), 2);
    EXPECT_STREQ(def.labelNameAt(1), "immune");
    EXPECT_EQ(def.labelValueAt(2), 10);
    EXPECT_STREQ(def.labelNameAt(2), "tumour");
    EXPECT_THROW(def.labelValueAt(-1), InvalidArgumentError);
    EXPECT_THROW(def.labelValueAt(3), InvalidArgumentError);
    EXPECT_THROW(def.labelNameAt(3), InvalidArgumentError);

    EXPECT_THROW(def.importsFile(ImportKind::GeoJson, nullptr), InvalidArgumentError);
    // An integer that is no enumerator is refused, not recorded as another declaration.
    EXPECT_THROW(def.importsFile(static_cast<ImportKind>(2), "other"), InvalidArgumentError);
    EXPECT_THROW(def.importsFile(static_cast<ImportKind>(-1), "other"), InvalidArgumentError);
    EXPECT_THROW(def.importPolicy(static_cast<ImportPolicy>(2)), InvalidArgumentError);
    EXPECT_THROW(def.importPolicy(static_cast<ImportPolicy>(-1)), InvalidArgumentError);
    EXPECT_STREQ(def.importPath(), "masks/nuclei.tif");
    EXPECT_EQ(def.importPolicyValue(), ImportPolicy::Permissive);
    EXPECT_THROW(def.labelValue(1, nullptr), InvalidArgumentError);
    EXPECT_THROW(def.labelValue(1, ""), InvalidArgumentError);
    EXPECT_EQ(def.importKind(), ImportKind::LabelMask);
    EXPECT_EQ(def.labelValueCount(), 3);

    StageDefinition copy(def);
    copy.importsFile(ImportKind::GeoJson, "cells.geojson");
    EXPECT_EQ(copy.importKind(), ImportKind::GeoJson);
    EXPECT_STREQ(copy.importPath(), "cells.geojson");
    EXPECT_STREQ(def.importPath(), "masks/nuclei.tif");
}

TEST(StageRecord, SameDeclarationComparesTheImport) {
    StageDefinition base("s");
    base.importsFile(ImportKind::LabelMask, "a.tif").labelValue(1, "tumour");
    const auto same = [&](const std::function<void(StageDefinition&)>& change) {
        StageDefinition d = base;
        change(d);
        return detail::sameDeclaration(base, d);
    };
    EXPECT_TRUE(same([](StageDefinition&) {}));
    EXPECT_TRUE(same([](StageDefinition& d) { d.labelValue(1, "stroma").labelValue(1, "tumour"); }));
    EXPECT_FALSE(same([](StageDefinition& d) { d.importsFile(ImportKind::LabelMask, "b.tif"); }));
    EXPECT_FALSE(same([](StageDefinition& d) { d.importsFile(ImportKind::GeoJson, "a.tif"); }));
    EXPECT_FALSE(same([](StageDefinition& d) { d.importPolicy(ImportPolicy::Permissive); }));
    EXPECT_FALSE(same([](StageDefinition& d) { d.labelValue(1, "stroma"); }));
    EXPECT_FALSE(same([](StageDefinition& d) { d.labelValue(2, "stroma"); }));
    EXPECT_FALSE(detail::sameDeclaration(base, StageDefinition("s")));
}

TEST(StageRecord, MalformedImportNamesTheMember) {
    Fixture f;
    StageDefinition def("s");
    def.writesLayer(f.nuclei).importsFile(ImportKind::LabelMask, "a.tif").labelValue(1, "tumour");
    const std::string json = detail::stageRecordJson(def, *f.store);
    ASSERT_NO_THROW(detail::stageFromRecord(json.c_str(), *f.store));
    const auto expectNames = [&](const std::string& from, const std::string& to, const char* named) {
        const std::string bad = replaced(json, from, to);
        ASSERT_NE(bad, json) << from;
        EXPECT_THROW(detail::stageFromRecord(bad.c_str(), *f.store), InvalidArgumentError) << bad;
        const std::string message = messageOf([&] { detail::stageFromRecord(bad.c_str(), *f.store); });
        EXPECT_TRUE(contains(message, named)) << message;
    };
    expectNames("\"stageRecordVersion\":2", "\"stageRecordVersion\":3", "stageRecordVersion is not 1 or 2");
    expectNames("\"import\":", "\"other\":", "'import'");
    expectNames("\"import\":{", "\"import\":7,\"other\":{", "'import'");
    expectNames("\"pipeline\":null", "\"pipeline\":{}", "'pipeline'");
    expectNames("\"kind\":\"LabelMask\"", "\"kind\":\"Bogus\"", "'kind'");
    expectNames("\"kind\":\"LabelMask\",", "", "'kind'");
    expectNames("\"path\":\"a.tif\"", "\"path\":5", "'path'");
    expectNames("\"policy\":\"Strict\"", "\"policy\":\"Bogus\"", "'policy'");
    expectNames("\"labelValues\":{\"1\":\"tumour\"}", "\"labelValues\":[]", "'labelValues'");
    for (const char* key : {"", "x", "1x", " 1", "+1", "01", "-0", "-", "9223372036854775808"}) {
        expectNames("{\"1\":", std::string("{\"") + key + "\":", "'labelValues'");
    }
    expectNames("\"1\":\"tumour\"", "\"1\":3", "'labelValues'");
    expectNames("\"1\":\"tumour\"", "\"1\":\"\"", "'labelValues'");
}
