// Requirements: UR-STG-14, UR-EXE-10
// An object stage run by StageRunner: a catalogued rule visits the selected objects of a layer
// and annotates them, under the transitions, counters and failure handling of a tile stage.
#include "common/raw_sqlite.hpp"
#include "common/temp_path.hpp"
#include "workspace/support/score_rule.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/event_journal.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

constexpr const char* kLabel = "test-positive";  // not in the standard vocabulary

// Nine 10 x 10 squares scored 0.1 to 0.9 from left to right.
std::string scoredSquares() {
    std::string out = R"({"type":"FeatureCollection","features":[)";
    for (int i = 0; i < 9; ++i) {
        const std::string x0 = std::to_string(10 + 50 * i), x1 = std::to_string(20 + 50 * i);
        out += (i == 0 ? "" : ",") + std::string(R"({"type":"Feature","geometry":{"type":"Polygon","coordinates":[[[)") +
               x0 + ",10],[" + x1 + ",10],[" + x1 + ",20],[" + x0 + ",20],[" + x0 +
               R"(,10]]]},"properties":{"measurements.score":0.)" + std::to_string(i + 1) + "}}";
    }
    return out + "]}";
}

OperationParameters flagParameters(double threshold) {
    return OperationParameters().setString("label", kLabel).setDouble("threshold", threshold);
}

// A workspace whose layer `cells` the stage `import` has filled with the scored squares.
struct Fixture {
    explicit Fixture(const Configuration& configuration = Configuration::defaults()) : config(configuration) {
        rule = testing_support::registerScoreFlagRule();
        fs::create_directories(dir.path());
        const fs::path slide = testing_support::writeBlobSlide(dir.path() / "slide.tif", 600, 600, 1);
        workspace =
            Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
        cells = workspace->layerLifecycle().declareSemantic("cells", workspace->layers().pixelLayer());
        const std::string geojson = (dir.path() / "cells.geojson").u8string();
        writeFile(fs::u8path(geojson), scoredSquares());
        StageDefinition def("import");
        def.writesLayer(cells).importsFile(ImportKind::GeoJson, geojson.c_str());
        producer = workspace->stages().declare(def);
        StageRunner(*workspace, producer).run();
    }
    ~Fixture() { workspace->close(); }

    // The stage `flag`: the rule over `selection`, the whole layer without one.
    StageDefinition flag(const OperationParameters& parameters) { return flag(parameters, ObjectQuery().layer(cells)); }
    StageDefinition flag(const OperationParameters& parameters, const ObjectQuery& selection) {
        StageDefinition def("flag");
        def.selectsObjects(selection).objectRule(rule, parameters);
        return def;
    }
    StageId declareFlag(double threshold) { return workspace->stages().declare(flag(flagParameters(threshold))); }

    StageStatus status(StageId stage) { return workspace->stages().status(stage); }
    const StageStateReader& states() { return workspace->store()->stageStates(); }
    VocabularyRegistry& vocabulary() { return workspace->store()->vocabulary(); }
    int64_t objectCount() { return workspace->store()->objects().count(ObjectQuery().layer(cells)); }

    // The left edges of the objects the stage labelled, ascending.
    std::vector<int64_t> flagged(StageId stage) {
        std::vector<int64_t> out;
        const StorePtr store = workspace->store();
        const CursorPtr cursor = store->objects().query(ObjectQuery().layer(cells));
        while (cursor->next()) {
            const ObjectId id = cursor->current().id();
            for (int32_t i = 0; i < store->annotations().labelCount(id); ++i) {
                if (store->annotations().labelAssertedBy(id, i) != stage) continue;
                EXPECT_STREQ(store->vocabulary().name(store->annotations().labelAt(id, i)), kLabel);
                out.push_back(cursor->current().boundingBox().x);
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    bool journalHolds(EventKind kind) {
        const EventCursorPtr cursor = workspace->store()->events().subscribe(EventJournal::kFromBeginning);
        while (cursor->next(0)) {
            if (cursor->current().kind() == kind) return true;
        }
        return false;
    }

    const char* rule = nullptr;
    TempDirectory dir;
    Configuration config;
    WorkspacePtr workspace;
    LayerId cells;
    StageId producer;  // `import`
};

Configuration batchesOf(int64_t size) {
    return ConfigurationBuilder(Configuration::defaults()).objectBatchSize(size).build();
}

// Runs the runner, expecting a StageError of the stage "flag" whose text holds `text`.
void expectRefused(StageRunner& runner, const std::string& text) {
    try {
        runner.run();
        FAIL() << "no StageError";
    } catch (const StageError& e) {
        EXPECT_STREQ(e.stageName(), "flag");
        EXPECT_NE(std::string(e.what()).find(text), std::string::npos) << e.what();
    }
}

using Report = std::tuple<std::string, double, int64_t, int64_t>;

class RecordReports : public ProgressObserver {
public:
    void onProgress(const char* stageName, double fraction, int64_t completed, int64_t total) override {
        reports.emplace_back(stageName, fraction, completed, total);
    }
    std::vector<Report> reports;
};

class CancelOnFirst : public ProgressObserver {
public:
    explicit CancelOnFirst(CancellationSource& source) : source_(source) {}
    void onProgress(const char*, double, int64_t completed, int64_t) override {
        last = completed;
        source_.cancel();
    }
    int64_t last = 0;

private:
    CancellationSource& source_;
};

}  // namespace

TEST(ObjectStage, RunsTheRuleOverTheSelectionAndCounts) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner runner(*f.workspace, id);
    runner.run();

    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_FALSE(f.workspace->stages().isStale(id));
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{210, 260, 310, 360, 410}));
    EXPECT_EQ(runner.objectsAnnotated(), 5);
    EXPECT_EQ(runner.objectsSkipped(), 4);
    EXPECT_EQ(runner.labelsRegistered(), 1);
    EXPECT_EQ(runner.objectsWritten(), 0);
    EXPECT_STREQ(f.states().outcome(id), "");
    EXPECT_STREQ(f.states().counters(id),
                 R"({"objectsWritten":0,"edgesAsserted":0,"derivedEdges":0,"truncatedObjects":0,"droppedPixels":0,)"
                 R"("removedObjects":0,"keptWholeObjects":0,"oversizeObjects":0,"objectsImported":0,)"
                 R"("labelsRegistered":1,"featuresSkipped":0,"objectsAnnotated":5,"objectsSkipped":4})");
}

TEST(ObjectStage, VisitsOnlyTheSelectedObjects) {
    Fixture f;
    const StageId id = f.workspace->stages().declare(
        f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).measurementAtMost("score", 0.65)));
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{210, 260}));
    EXPECT_EQ(runner.objectsAnnotated(), 2);
    EXPECT_EQ(runner.objectsSkipped(), 4);
}

TEST(ObjectStage, RerunDiscardsTheEarlierAnnotationsAndKeepsTheObjects) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner(*f.workspace, id).run();
    ASSERT_EQ(f.flagged(id).size(), 5u);

    ASSERT_EQ(f.declareFlag(0.85), id);
    EXPECT_TRUE(f.workspace->stages().isStale(id));
    StageRunner again(*f.workspace, id);
    again.run();
    EXPECT_TRUE(again.isRerun());
    EXPECT_EQ(f.flagged(id), (std::vector<int64_t>{410}));
    EXPECT_EQ(again.objectsAnnotated(), 1);
    EXPECT_EQ(again.objectsSkipped(), 8);
    EXPECT_EQ(again.labelsRegistered(), 0) << "the first run registered the label";
    EXPECT_EQ(f.objectCount(), 9);
}

TEST(ObjectStage, GoesStaleWhenTheLayersProducerReruns) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    const StageRegistry& stages = f.workspace->stages();
    ASSERT_EQ(stages.dependencyCount(id), 1);  // through the selection's layer alone
    EXPECT_EQ(stages.dependencyAt(id, 0), f.producer);
    EXPECT_FALSE(stages.isExplicitDependency(id, 0));
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));

    StageRunner(*f.workspace, f.producer).run();
    EXPECT_TRUE(stages.isStale(id));
    StageRunner(*f.workspace, id).run();
    EXPECT_FALSE(stages.isStale(id));
    EXPECT_EQ(f.flagged(id).size(), 5u);
}

TEST(ObjectStage, ACancelledTokenBeforeTheRunChangesNothing) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    const int32_t labels = f.vocabulary().count();
    CancellationSource source;
    source.cancel();
    StageRunner runner(*f.workspace, id);
    runner.cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "flag");
    }
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_FALSE(f.journalHolds(EventKind::ObjectsAnnotated));
    EXPECT_EQ(f.vocabulary().count(), labels);
}

TEST(ObjectStage, CancellationDuringThePassLeavesCancelled) {
    Fixture f(batchesOf(2));
    // Every object is labelled, so the first report, after two objects, follows a committed batch.
    const StageId id = f.declareFlag(0.0);
    CancellationSource source;
    CancelOnFirst observer(source);
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).cancellation(source.token());
    try {
        runner.run();
        FAIL() << "no CancelledError";
    } catch (const CancelledError& e) {
        EXPECT_STREQ(e.stageName(), "flag");
        EXPECT_NE(std::string(e.what()).find("stage \"flag\" was cancelled"), std::string::npos) << e.what();
    }
    EXPECT_EQ(observer.last, 2) << "the pass went on after the cancellation";
    EXPECT_TRUE(f.journalHolds(EventKind::ObjectsAnnotated)) << "no batch was committed before the cancellation";
    EXPECT_EQ(f.workspace->store()->annotations().labelAnnotationCount(), 0);
    EXPECT_EQ(f.status(id), StageStatus::Cancelled);
    EXPECT_STREQ(f.states().outcome(id), "cancelled");
    EXPECT_STREQ(f.states().counters(id), "{}");
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 0);
    EXPECT_EQ(f.objectCount(), 9);
}

TEST(ObjectStage, ARuleNamingAnUndeclaredStageIsRefusedAtTheGate) {
    Fixture f;
    const int32_t labels = f.vocabulary().count();
    const StageId id = f.workspace->stages().declare(f.flag(flagParameters(0.45).setString("source", "x")));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused,
                  "stage \"flag\" cannot run: parameter 'source' names stage \"x\", which the stage does not "
                  "declare with dependsOn");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
    EXPECT_EQ(f.vocabulary().count(), labels);

    // Declared, it runs; `import` asserted no score, it produced one, so every object is skipped.
    StageDefinition declared = f.flag(flagParameters(0.45).setString("source", "import"));
    declared.dependsOn("import");
    ASSERT_EQ(f.workspace->stages().declare(declared), id);
    StageRunner runner(*f.workspace, id);
    runner.run();
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 9);
}

TEST(ObjectStage, ARefusedRerunKeepsTheEarlierAnnotations) {
    Fixture f;
    const StageId id = f.declareFlag(0.45);
    StageRunner(*f.workspace, id).run();
    f.workspace->stages().declare(f.flag(flagParameters(0.45).setString("source", "x")));
    StageRunner refused(*f.workspace, id);
    expectRefused(refused, "parameter 'source'");
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(f.flagged(id).size(), 5u);
}

TEST(ObjectStage, ARuleTheCatalogCannotCreateIsRefusedAtTheGate) {
    Fixture f;
    const auto refusalOf = [&f](const char* rule, const OperationParameters& parameters, const std::string& text) {
        StageDefinition def("flag");
        def.selectsObjects(ObjectQuery().layer(f.cells)).objectRule(rule, parameters);
        const StageId id = f.workspace->stages().declare(def);
        StageRunner runner(*f.workspace, id);
        expectRefused(runner, text);
        EXPECT_EQ(f.status(id), StageStatus::Pending);
    };
    refusalOf("object.test.unknown", OperationParameters(), "no object rule named 'object.test.unknown' is registered");
    refusalOf("pixel.gaussian_blur", OperationParameters(), "'pixel.gaussian_blur' is an operation, not an object rule");
    refusalOf(f.rule, OperationParameters(), "the parameter 'label' is missing");  // a required parameter is missing
}

TEST(ObjectStage, UnknownLabelInSelectionIsRefusedAtTheGate) {
    Fixture f;
    const auto declare = [&f] {
        return f.workspace->stages().declare(
            f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).label(LabelId(999))));
    };
    // A label the store does not hold is refused by the declaration: the record names it.
    EXPECT_THROW(declare(), InvalidArgumentError);

    // One a newer library's vocabulary put in the store is declared, and refused at the gate.
    const std::string path = (f.dir.path() / "ws").u8string();
    f.workspace->close();
    rawExec(fs::u8path(path) / "workspace.store", "INSERT INTO labels(id, name, origin) VALUES (999, 'newer', 0)");
    f.workspace = Workspace::open(path.c_str(), f.config);
    const StageId id = declare();
    StageRunner runner(*f.workspace, id);
    expectRefused(runner, "stage \"flag\" cannot run: its selection filters on label 999, which this library's "
                          "vocabulary does not know");
    EXPECT_EQ(f.status(id), StageStatus::Pending);
}

TEST(ObjectStage, ProgressReportsVisitedOverTotal) {
    Fixture f(batchesOf(4));
    const StageId id = f.declareFlag(0.45);
    RecordReports observer;
    StageRunner(*f.workspace, id).progress(&observer).run();
    EXPECT_EQ(observer.reports,
              (std::vector<Report>{{"flag", 4.0 / 9.0, 4, 9}, {"flag", 8.0 / 9.0, 8, 9}, {"flag", 1.0, 9, 9}}));
}

TEST(ObjectStage, AnEmptySelectionCompletes) {
    Fixture f;
    const StageId id = f.workspace->stages().declare(
        f.flag(flagParameters(0.45), ObjectQuery().layer(f.cells).measurementAtLeast("score", 2.0)));
    RecordReports observer;
    StageRunner runner(*f.workspace, id);
    runner.progress(&observer).run();
    EXPECT_EQ(f.status(id), StageStatus::Complete);
    EXPECT_EQ(runner.objectsAnnotated(), 0);
    EXPECT_EQ(runner.objectsSkipped(), 0);
    EXPECT_EQ(observer.reports, (std::vector<Report>{{"flag", 1.0, 0, 0}}));
}
