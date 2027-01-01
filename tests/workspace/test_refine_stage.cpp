// Requirements: UR-SEG-11, UR-SEG-18, UR-STG-8, UR-STG-11, UR-STG-12
// The two-stage layout of the object-refinement design (§7) through the workspace: a raw
// primitive layer segmented by one stage, refined by a second into a semantic layer with
// derived-from edges.
#include "workspace/support/test_slide.hpp"

#include <workspace/detail/stage_record.hpp>

#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

// What the clump slide draws (testing_support::writeClumpSlide).
constexpr int64_t kRawObjects = 9;
constexpr int64_t kPale = 2;   // plane.0.mean 100, area about 450
constexpr int64_t kClumps = 3; // area about 830, each two discs of radius 12
// Bounds between what the slide's objects measure.
constexpr double kJunkMeanAtMost = 150.0;  // pale 100, every other object 220
constexpr double kClumpAreaAtLeast = 600.0; // a disc about 450, a clump about 830

// The raw stage: grey, then connected components measuring what the selections bound.
PipelineSpec rawChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("segment.connected_components",
                   OperationParameters().setString("measurements", "Area,Perimeter,Shape,PlaneMean"));
    return spec;
}

// The refinement chain: grey, then segment.refine_objects over the raw layer bound as "all",
// removing "junk" and splitting "clumps" through the distance transform of each clump's mask.
PipelineSpec refineChain() {
    const RefineObjectsParameters parameters =
        RefineObjectsParameters()
            .auxiliaryName("all")
            .addAction(RefineAction().select("junk"))
            .addAction(RefineAction()
                           .select("clumps")
                           .addOperation("pixel.distance_transform",
                                         OperationParameters().setInt("maximumDistancePx", 16))
                           .addOperation("segment.watershed",
                                         OperationParameters().setInt("minimumMarkerDistancePx", 3)));
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("segment.refine_objects", makeRefineObjects(parameters)->parameters());
    return spec;
}

ObjectQuery junkQuery(LayerId raw, const char* measurement = "plane.0.mean") {
    return ObjectQuery().layer(raw).measurementAtMost(measurement, kJunkMeanAtMost);
}

ObjectQuery clumpsQuery(LayerId raw) { return ObjectQuery().layer(raw).measurementAtLeast("area", kClumpAreaAtLeast); }

StageDefinition refinedStage(LayerId raw, LayerId target, const ObjectQuery& junk) {
    StageDefinition def("refined");
    def.readsLayerAsRaster("all", raw, LayerRasterContent::ObjectAnchor)
        .readsLayerAsRaster("junk", junk, LayerRasterContent::ObjectAnchor)
        .readsLayerAsRaster("clumps", clumpsQuery(raw), LayerRasterContent::ObjectAnchor)
        .restrictToLayer(raw)
        .writesLayer(target)
        .pipeline(refineChain());
    return def;
}

// A raw stage that over-segments: the slide's distance transform flooded, each clump in two
// touching objects.
PipelineSpec halvesChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed", OperationParameters().setDouble("value", 50.0));
    spec.operation("pixel.distance_transform", OperationParameters().setInt("maximumDistancePx", 16));
    spec.operation("segment.watershed", OperationParameters().setInt("minimumMarkerDistancePx", 3));
    return spec;
}

// Merges the touching objects of the layer bound as "all".
PipelineSpec mergeChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.then(makeRefineObjects(
        RefineObjectsParameters().auxiliaryName("all").addAction(RefineAction().select("all").mergeDistancePx(0))));
    return spec;
}

// The clump slide in a workspace with a primitive layer "nuclei_raw" written by stage "raw"
// and a semantic layer "nuclei" for stage "refined".
struct Fixture {
    explicit Fixture(const char* junkMeasurement = "plane.0.mean") {
        fs::create_directories(dir.path());
        const fs::path slide = testing_support::writeClumpSlide(dir.path() / "slide.tif", 400, 400);
        workspacePath = (dir.path() / "ws").u8string();
        workspace = Workspace::create(workspacePath.c_str(), slide.u8string().c_str(), 0, Configuration::defaults());
        LayerLifecycle& life = workspace->layerLifecycle();
        raw = life.declarePrimitive("nuclei_raw");
        nuclei = life.declareSemantic("nuclei", workspace->layers().pixelLayer());
        StageDefinition rawDef("raw");
        rawDef.writesLayer(raw).pipeline(rawChain());
        rawStage = stages().declare(rawDef);
        declared = refinedStage(raw, nuclei, junkQuery(raw, junkMeasurement));
        refined = stages().declare(declared);
    }
    ~Fixture() {
        if (workspace) workspace->close();
    }

    StageRegistry& stages() { return workspace->stages(); }
    Store& store() { return *workspace->store(); }
    int64_t count(const ObjectQuery& query) { return store().objects().count(query); }
    int64_t objectsOf(LayerId layer) { return count(ObjectQuery().layer(layer)); }

    std::vector<ObjectRecord> objects(const ObjectQuery& query) {
        std::vector<ObjectRecord> records;
        const CursorPtr cursor = store().objects().query(query);
        while (cursor->next()) records.push_back(cursor->current());
        return records;
    }
    std::vector<ObjectId> originsOf(ObjectId derived) {
        std::vector<ObjectId> ids;
        const CursorPtr cursor = store().edges().originsOf(derived);
        while (cursor->next()) ids.push_back(cursor->current().id());
        return ids;
    }
    int64_t derivedCount(ObjectId primitive) {
        int64_t n = 0;
        const CursorPtr cursor = store().edges().derivedFrom(primitive);
        while (cursor->next()) ++n;
        return n;
    }

    TempDirectory dir;
    std::string workspacePath;
    WorkspacePtr workspace;
    LayerId raw, nuclei;
    StageId rawStage, refined;
    StageDefinition declared{"refined"};
};

bool sameId(ObjectId a, ObjectId b) { return a.anchorPacked() == b.anchorPacked() && a.layer() == b.layer(); }

bool containsId(const std::vector<ObjectRecord>& records, ObjectId id) {
    return std::any_of(records.begin(), records.end(), [id](const ObjectRecord& r) { return sameId(r.id(), id); });
}

} // namespace

TEST(WorkspaceRefine, TwoStageLayoutRefinesAndLinks) {
    Fixture f;
    StageRunner(*f.workspace, f.rawStage).run();
    ASSERT_EQ(f.objectsOf(f.raw), kRawObjects);
    const std::vector<ObjectRecord> raw = f.objects(ObjectQuery().layer(f.raw));
    const std::vector<ObjectRecord> junk = f.objects(junkQuery(f.raw));
    const std::vector<ObjectRecord> clumps = f.objects(clumpsQuery(f.raw));
    ASSERT_EQ(static_cast<int64_t>(junk.size()), kPale);
    ASSERT_EQ(static_cast<int64_t>(clumps.size()), kClumps);
    const int64_t selected = static_cast<int64_t>(junk.size() + clumps.size());
    ASSERT_GT(selected, 0);
    ASSERT_LT(selected, kRawObjects);

    StageRunner runner(*f.workspace, f.refined);
    runner.run();
    EXPECT_EQ(f.stages().status(f.refined), StageStatus::Complete);

    // The junk removed, each clump in two, every other object passed through.
    const std::vector<ObjectRecord> refined = f.objects(ObjectQuery().layer(f.nuclei));
    const int64_t refinedCount = static_cast<int64_t>(refined.size());
    EXPECT_EQ(refinedCount, kRawObjects - kPale + kClumps);
    EXPECT_GT(refinedCount, selected);
    EXPECT_EQ(runner.objectsWritten(), refinedCount);
    EXPECT_EQ(runner.removedObjects(), kPale);
    EXPECT_EQ(runner.keptWholeObjects(), 0);
    EXPECT_EQ(runner.mergedObjects(), 0);
    EXPECT_EQ(runner.oversizeObjects(), 0);
    EXPECT_EQ(runner.derivedEdges(), refinedCount);
    EXPECT_EQ(runner.edgesAsserted(), runner.derivedEdges());
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), refinedCount);

    // Every refined object has exactly one derived-from edge, to a raw object.
    std::map<int64_t, int64_t> piecesOf;  // raw anchor -> refined objects derived from it
    for (const ObjectRecord& object : refined) {
        const std::vector<ObjectId> origins = f.originsOf(object.id());
        ASSERT_EQ(origins.size(), 1u) << "refined object at " << object.id().anchorPacked();
        EXPECT_TRUE(containsId(raw, origins.front()));
        EXPECT_FALSE(containsId(junk, origins.front())) << "a junk object was removed";
        ++piecesOf[origins.front().anchorPacked()];
    }
    for (const ObjectRecord& object : junk) EXPECT_EQ(f.derivedCount(object.id()), 0);
    for (const ObjectRecord& object : clumps) {
        EXPECT_EQ(f.derivedCount(object.id()), 2);
        EXPECT_EQ(piecesOf[object.id().anchorPacked()], 2);
    }
    for (const ObjectRecord& object : raw) {
        if (containsId(junk, object.id()) || containsId(clumps, object.id())) continue;
        EXPECT_EQ(f.derivedCount(object.id()), 1) << "an unselected object passes through once";
    }

    // The raw layer is untouched and its objects derive from nothing.
    EXPECT_EQ(f.objectsOf(f.raw), kRawObjects);
    for (const ObjectRecord& object : raw) EXPECT_TRUE(f.originsOf(object.id()).empty());
}

// Each clump's two halves, separate objects in the stored raw layer, merge into one object that
// is linked to both; the merged count reaches the runner and the stored stage state.
TEST(WorkspaceRefine, MergingStageLinksEveryMemberAndStoresTheCount) {
    Fixture f;
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId halves = life.declarePrimitive("halves");
    const LayerId whole = life.declareSemantic("whole", f.workspace->layers().pixelLayer());
    StageDefinition halvesDef("halves");
    halvesDef.writesLayer(halves).pipeline(halvesChain());
    StageRunner(*f.workspace, f.stages().declare(halvesDef)).run();
    const std::vector<ObjectRecord> raw = f.objects(ObjectQuery().layer(halves));
    ASSERT_EQ(static_cast<int64_t>(raw.size()), kRawObjects + kClumps) << "each clump in two";

    StageDefinition mergeDef("merge");
    mergeDef.readsLayerAsRaster("all", halves, LayerRasterContent::ObjectAnchor).writesLayer(whole).pipeline(mergeChain());
    const StageId merge = f.stages().declare(mergeDef);
    StageRunner runner(*f.workspace, merge);
    runner.run();
    EXPECT_EQ(f.stages().status(merge), StageStatus::Complete);
    EXPECT_EQ(runner.mergedObjects(), kClumps);
    EXPECT_EQ(runner.removedObjects(), 0);
    EXPECT_EQ(runner.keptWholeObjects(), 0);
    EXPECT_EQ(runner.oversizeObjects(), 0);

    rapidjson::Document counters;
    counters.Parse(f.store().stageStates().counters(merge));
    ASSERT_TRUE(counters.IsObject());
    ASSERT_TRUE(counters.HasMember("mergedObjects"));
    EXPECT_EQ(counters["mergedObjects"].GetInt64(), runner.mergedObjects());

    // One edge per member: two for a merged clump, one for every other object.
    const std::vector<ObjectRecord> merged = f.objects(ObjectQuery().layer(whole));
    EXPECT_EQ(static_cast<int64_t>(merged.size()), kRawObjects);
    EXPECT_EQ(runner.derivedEdges(), static_cast<int64_t>(raw.size()));
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), static_cast<int64_t>(raw.size()));
    int64_t linkedToTwo = 0;
    for (const ObjectRecord& object : merged) {
        const std::vector<ObjectId> origins = f.originsOf(object.id());
        for (const ObjectId origin : origins) EXPECT_TRUE(containsId(raw, origin));
        if (origins.size() == 2) {
            EXPECT_FALSE(sameId(origins[0], origins[1]));
            ++linkedToTwo;
        } else {
            EXPECT_EQ(origins.size(), 1u) << "object at " << object.id().anchorPacked();
        }
    }
    EXPECT_EQ(linkedToTwo, kClumps);
    for (const ObjectRecord& object : raw) EXPECT_EQ(f.derivedCount(object.id()), 1);
}

TEST(WorkspaceRefine, DroppingTheRawLayerKeepsRefinedObjectsAndEdges) {
    Fixture f;
    StageRunner(*f.workspace, f.rawStage).run();
    StageRunner(*f.workspace, f.refined).run();
    const int64_t refined = f.objectsOf(f.nuclei);
    ASSERT_EQ(refined, kRawObjects - kPale + kClumps);
    ASSERT_EQ(f.store().edges().derivedFromEdgeCount(), refined);

    f.workspace->layerLifecycle().drop(f.raw);
    EXPECT_TRUE(f.workspace->layerLifecycle().isDropped(f.raw));
    EXPECT_EQ(f.workspace->layerLifecycle().droppedObjectCount(f.raw), kRawObjects);
    EXPECT_EQ(f.objectsOf(f.nuclei), refined);
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), refined) << "the edges stay, their primitives gone";
    for (const ObjectRecord& object : f.objects(ObjectQuery().layer(f.nuclei))) {
        EXPECT_TRUE(f.originsOf(object.id()).empty()) << "a dropped primitive is no longer visible";
    }
    EXPECT_EQ(f.stages().status(f.refined), StageStatus::Complete);
    EXPECT_FALSE(f.stages().isStale(f.refined)) << "dropping marks nothing stale";
}

TEST(WorkspaceRefine, RerunningTheRawStageMarksRefinedStale) {
    Fixture f;
    StageRunner(*f.workspace, f.rawStage).run();
    StageRunner(*f.workspace, f.refined).run();
    ASSERT_FALSE(f.stages().isStale(f.refined));

    StageRunner(*f.workspace, f.rawStage).run();
    EXPECT_TRUE(f.stages().isStale(f.refined));
    EXPECT_FALSE(f.stages().isStale(f.rawStage));

    // Run again, the refined stage is fresh and holds what it held, linked to the new raw objects.
    StageRunner runner(*f.workspace, f.refined);
    runner.run();
    EXPECT_FALSE(f.stages().isStale(f.refined));
    EXPECT_EQ(f.objectsOf(f.nuclei), kRawObjects - kPale + kClumps);
    EXPECT_EQ(runner.derivedEdges(), kRawObjects - kPale + kClumps);
    for (const ObjectRecord& object : f.objects(ObjectQuery().layer(f.nuclei))) {
        EXPECT_EQ(f.originsOf(object.id()).size(), 1u);
    }
}

TEST(WorkspaceRefine, UnknownMeasurementSelectsNothing) {
    Fixture f("no.such.measurement");
    StageRunner(*f.workspace, f.rawStage).run();
    ASSERT_EQ(f.count(junkQuery(f.raw, "no.such.measurement")), 0);

    StageRunner runner(*f.workspace, f.refined);
    runner.run();
    EXPECT_EQ(f.stages().status(f.refined), StageStatus::Complete);
    // Nothing removed: the pale discs pass through. The clumps, selected by a measurement the raw
    // stage recorded, still split, so the layer holds the raw count plus one piece per clump.
    EXPECT_EQ(f.objectsOf(f.nuclei), kRawObjects + kClumps);
    EXPECT_EQ(runner.derivedEdges(), kRawObjects + kClumps);
    for (const ObjectRecord& pale : f.objects(junkQuery(f.raw))) EXPECT_EQ(f.derivedCount(pale.id()), 1);
}

TEST(WorkspaceRefine, RecordRoundTripsTheRefinedStage) {
    Fixture f;
    StageRunner(*f.workspace, f.rawStage).run();
    StageRunner(*f.workspace, f.refined).run();
    const int64_t refinedCount = f.objectsOf(f.nuclei);
    f.workspace->close();
    f.workspace = Workspace::open(f.workspacePath.c_str(), Configuration::defaults());

    StageId reopened;
    ASSERT_TRUE(f.stages().find("refined", reopened));
    EXPECT_EQ(reopened, f.refined);
    const StageDefinition& back = f.stages().definition(reopened);
    EXPECT_TRUE(detail::sameDeclaration(back, f.declared));
    // The query bindings, bounds included, and the actions as declared.
    ASSERT_EQ(back.rasterLayerCount(), 3);
    for (int32_t i = 0; i < back.rasterLayerCount(); ++i) {
        const ObjectQuery& query = back.rasterQueryAt(i);
        const std::string binding = back.rasterBindingAt(i);
        if (binding == "junk") {
            ASSERT_EQ(query.measurementBoundCount(), 1);
            EXPECT_STREQ(query.measurementBoundAt(0).name, "plane.0.mean");
            EXPECT_EQ(query.measurementBoundAt(0).value, kJunkMeanAtMost);
            EXPECT_FALSE(query.measurementBoundAt(0).isLowerBound);
        } else if (binding == "clumps") {
            ASSERT_EQ(query.measurementBoundCount(), 1);
            EXPECT_STREQ(query.measurementBoundAt(0).name, "area");
            EXPECT_EQ(query.measurementBoundAt(0).value, kClumpAreaAtLeast);
            EXPECT_TRUE(query.measurementBoundAt(0).isLowerBound);
        } else {
            EXPECT_EQ(binding, "all");
            EXPECT_EQ(query.measurementBoundCount(), 0);
        }
    }
    const PipelineSpec& pipeline = back.pipeline();
    ASSERT_EQ(pipeline.operationCount(), 2);
    EXPECT_STREQ(pipeline.operationName(1), "segment.refine_objects");
    EXPECT_STREQ(pipeline.operationParameters(1).getString("actions", ""),
                 f.declared.pipeline().operationParameters(1).getString("actions", "?"));

    // Declaring the same stage again changes nothing, and its re-run replaces what it wrote.
    EXPECT_EQ(f.stages().declare(refinedStage(f.raw, f.nuclei, junkQuery(f.raw))), f.refined);
    EXPECT_FALSE(f.stages().isStale(f.refined));
    StageRunner rerun(*f.workspace, f.refined);
    EXPECT_TRUE(rerun.isRerun());
    rerun.run();
    EXPECT_EQ(f.objectsOf(f.nuclei), refinedCount);
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), refinedCount);

    // A changed bound re-declares: the same id, marked stale.
    StageDefinition changed = refinedStage(f.raw, f.nuclei, ObjectQuery().layer(f.raw).measurementAtMost("plane.0.mean", 50.0));
    EXPECT_FALSE(detail::sameDeclaration(changed, f.declared));
    EXPECT_EQ(f.stages().declare(changed), f.refined);
    EXPECT_TRUE(f.stages().isStale(f.refined));
    EXPECT_TRUE(detail::sameDeclaration(f.stages().definition(f.refined), changed));
}
