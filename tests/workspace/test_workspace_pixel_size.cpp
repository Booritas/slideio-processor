// Requirements: UR-SEG-6, UR-STG-1, UR-STG-8
// The level-0 pixel-size override on a workspace: stored in the store's meta table, applied by
// the change table of the design (§4.3), cleared by clearPixelSize().
#include "common/raw_sqlite.hpp"
#include "common/temp_path.hpp"
#include "storage/store_format_golden.hpp"
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;
using testing_support::writeBlobSlide;

namespace fs = std::filesystem;

namespace {

constexpr double kDpi = 72.0;
constexpr double kSlideMicrons = 25400.0 / kDpi;

PipelineSpec trivialChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    return spec;
}

// A 72 dpi (or uncalibrated) slide and a workspace path beside it.
struct Prepared {
    explicit Prepared(double dpi = kDpi) {
        fs::create_directories(dir.path());
        slide = writeBlobSlide(dir.path() / "slide.tif", 300, 300, 1, dpi);
        workspace = dir.path() / "ws";
    }

    std::string slideUtf8() const { return slide.u8string(); }
    std::string workspaceUtf8() const { return workspace.u8string(); }

    WorkspacePtr create(std::optional<double> pixelSize = std::nullopt) const {
        if (!pixelSize) return Workspace::create(workspaceUtf8().c_str(), slideUtf8().c_str(), 0, config);
        return Workspace::create(workspaceUtf8().c_str(), slideUtf8().c_str(), 0, config, *pixelSize);
    }
    WorkspacePtr open(std::optional<double> pixelSize = std::nullopt) const {
        if (!pixelSize) return Workspace::open(workspaceUtf8().c_str(), config);
        return Workspace::open(workspaceUtf8().c_str(), config, *pixelSize);
    }
    WorkspacePtr openReadOnly() const { return Workspace::openReadOnly(workspaceUtf8().c_str(), config); }

    TempDirectory dir;
    fs::path slide;
    fs::path workspace;
    Configuration config = Configuration::defaults();
};

// Declares stage "a" and stage "b" (which depends on "a") and marks both complete and fresh.
void declareAndComplete(Workspace& ws) {
    const LayerId la = ws.layerLifecycle().declareSemantic("la", ws.layers().pixelLayer());
    const LayerId lb = ws.layerLifecycle().declareSemantic("lb", ws.layers().pixelLayer());
    StageDefinition a("a");
    a.writesLayer(la).pipeline(trivialChain());
    StageDefinition b("b");
    b.writesLayer(lb).pipeline(trivialChain()).dependsOn("a");
    const StageId ida = ws.stages().declare(a);
    const StageId idb = ws.stages().declare(b);
    for (const StageId id : {ida, idb}) {
        ws.store()->stageStateWriter().setStatus(id, StageStatus::Complete);
        ws.store()->stageStateWriter().setStale(id, false);
    }
}

// The override as the store holds it.
std::optional<double> storedOverride(Workspace& ws) {
    double value = 0.0;
    if (!ws.store()->pixelSizeOverrideMicrons(value)) return std::nullopt;
    return value;
}

std::vector<bool> staleFlags(Workspace& ws) {
    std::vector<bool> flags;
    for (int32_t i = 0; i < ws.stages().count(); ++i) flags.push_back(ws.stages().isStale(ws.stages().at(i)));
    return flags;
}

std::vector<StageStatus> statuses(Workspace& ws) {
    std::vector<StageStatus> out;
    for (int32_t i = 0; i < ws.stages().count(); ++i) out.push_back(ws.stages().status(ws.stages().at(i)));
    return out;
}

const std::vector<bool> kNoneStale{false, false};
const std::vector<bool> kAllStale{true, true};

// A workspace on a 72 dpi slide, created with `pixelSize`, both stages complete, closed.
void prepareWorkspace(const Prepared& t, std::optional<double> pixelSize) {
    WorkspacePtr ws = t.create(pixelSize);
    declareAndComplete(*ws);
    ws->close();
}


// Writes `value` (an SQL literal) into the override's meta row, as a store edited by hand would hold it.
void writeOverrideRow(const Prepared& t, const char* value) {
    rawExec(t.workspace / "workspace.store",
            (std::string("INSERT OR REPLACE INTO meta(key, value) VALUES ('pixel_size_override_um', ") + value + ")")
                .c_str());
}

}  // namespace

// An unusable stored value (0, not finite, not a REAL) is no override, as the queries treat it:
// opening with the slide's own value stores nothing and marks no stage stale.
TEST(WorkspacePixelSize, UnusableStoredZeroIsNoOverrideAtOpen) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    writeOverrideRow(t, "0.0");
    WorkspacePtr ws = t.open(kSlideMicrons);
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_NEAR(ws->pixelSizeMicrons(), kSlideMicrons, 1e-6);
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.0));  // the row is left as found
}

TEST(WorkspacePixelSize, UnusableStoredIntegerIsNoOverrideAtOpen) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    writeOverrideRow(t, "1");
    WorkspacePtr ws = t.open(kSlideMicrons);
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    EXPECT_FALSE(storedOverride(*ws).has_value());
}

// clearPixelSize() on an unusable row deletes the row, so the open's warning stops, and marks
// nothing stale: no override was in effect.
TEST(WorkspacePixelSize, ClearOnUnusableStoredValueDeletesTheRow) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    writeOverrideRow(t, "-3.0");
    WorkspacePtr ws = t.open();
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(-3.0));
    ws->clearPixelSize();
    EXPECT_FALSE(storedOverride(*ws).has_value());
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    EXPECT_FALSE(ws->pixelSizeOverridden());
}

// A row of another type (an INTEGER) reads as absent, and clearPixelSize() deletes it too.
TEST(WorkspacePixelSize, ClearOnNonRealStoredRowDeletesIt) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    writeOverrideRow(t, "1");
    {
        WorkspacePtr ws = t.open();
        ws->clearPixelSize();
        EXPECT_EQ(staleFlags(*ws), kNoneStale);
        ws->close();
    }
    EXPECT_EQ(rawCount(t.workspace / "workspace.store", "SELECT count(*) FROM meta WHERE key = 'pixel_size_override_um'"),
              0);
}

// clearPixelSize() groups its writes in a StageStateWriter::Batch of its own, so a thread that
// already holds one on the store is refused (one batch per thread and store), and nothing changes.
TEST(WorkspacePixelSize, ClearWhileThisThreadHoldsABatchThrows) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.open();
    {
        StageStateWriter::Batch batch(ws->store()->stageStateWriter());
        EXPECT_THROW(ws->clearPixelSize(), InvalidArgumentError);
    }
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.25));
    EXPECT_TRUE(ws->pixelSizeOverridden());
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    ws->clearPixelSize();  // outside the batch it works
    EXPECT_FALSE(storedOverride(*ws).has_value());
    EXPECT_EQ(staleFlags(*ws), kAllStale);
}

#ifdef _WIN32
// A failure after the pixel size would have been applied (here the scratch directory cannot be
// cleared, one of its files being held open) leaves the stored override and the stages as they were.
TEST(WorkspacePixelSize, FailedOpenChangesNothing) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    {
        std::ofstream held(t.workspace / "scratch" / "held.tmp");
        ASSERT_TRUE(held.is_open());
        EXPECT_THROW(t.open(0.5), IoError);
    }
    WorkspacePtr ws = t.open();
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.25));
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
}
#endif

TEST(WorkspacePixelSize, SeventyTwoDpiSlideReports352Micrometres) {
    const Prepared t;
    auto slide = slideio::openSlide(t.slideUtf8(), "");
    ASSERT_TRUE(slide);
    const auto resolution = slide->getScene(0)->getResolution();
    EXPECT_NEAR(pixelSizeMicronsFromResolution(std::get<0>(resolution), std::get<1>(resolution)), kSlideMicrons,
                1e-6);
}

TEST(WorkspacePixelSize, NoOverrideReportsTheSlidesValue) {
    const Prepared t;
    WorkspacePtr ws = t.create();
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_NEAR(ws->pixelSizeMicrons(), kSlideMicrons, 1e-6);
}

TEST(WorkspacePixelSize, UncalibratedSlideReportsZero) {
    const Prepared t(0.0);
    WorkspacePtr ws = t.create();
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.0);
}

TEST(WorkspacePixelSize, CreateStoresOverride) {
    const Prepared t;
    {
        WorkspacePtr ws = t.create(0.25);
        EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
        EXPECT_TRUE(ws->pixelSizeOverridden());
        EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.25));
        ws->close();
        // Answers after close() with the last value.
        EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
        EXPECT_TRUE(ws->pixelSizeOverridden());
    }
    WorkspacePtr again = t.open();
    EXPECT_EQ(again->pixelSizeMicrons(), 0.25);
    EXPECT_TRUE(again->pixelSizeOverridden());
}

TEST(WorkspacePixelSize, SceneOverloadsTakeTheValueToo) {
    const Prepared t;
    auto slide = slideio::openSlide(t.slideUtf8(), "");
    auto scene = slide->getScene(0);
    {
        WorkspacePtr ws = Workspace::create(t.workspaceUtf8().c_str(), scene, t.slideUtf8().c_str(), 0, t.config, 0.25);
        EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
        ws->close();
    }
    WorkspacePtr again = Workspace::open(t.workspaceUtf8().c_str(), scene, 0, t.config, 0.5);
    EXPECT_EQ(again->pixelSizeMicrons(), 0.5);
    EXPECT_TRUE(again->pixelSizeOverridden());
}

TEST(WorkspacePixelSize, NoValueKeepsStored) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.open(std::nullopt);
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    EXPECT_EQ(statuses(*ws), (std::vector<StageStatus>{StageStatus::Complete, StageStatus::Complete}));
}

TEST(WorkspacePixelSize, RestatingSlideValueStoresNothing) {
    const Prepared t;
    prepareWorkspace(t, kSlideMicrons);
    {
        WorkspacePtr ws = t.open(std::nullopt);
        EXPECT_FALSE(ws->pixelSizeOverridden());
        EXPECT_FALSE(storedOverride(*ws).has_value());
        EXPECT_EQ(staleFlags(*ws), kNoneStale);
    }
    WorkspacePtr ws = t.open(kSlideMicrons);
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
}

TEST(WorkspacePixelSize, SameValueChangesNothing) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.open(0.25);
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
}

TEST(WorkspacePixelSize, NewValueMarksAllStale) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.open(0.5);
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.5);
    EXPECT_TRUE(ws->pixelSizeOverridden());
    EXPECT_EQ(staleFlags(*ws), kAllStale);
    ws->close();
    WorkspacePtr again = t.openReadOnly();
    EXPECT_EQ(again->pixelSizeMicrons(), 0.5);
    EXPECT_EQ(staleFlags(*again), kAllStale);
}

TEST(WorkspacePixelSize, FirstOverrideMarksAllStale) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    WorkspacePtr ws = t.open(0.25);
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
    EXPECT_TRUE(ws->pixelSizeOverridden());
    EXPECT_EQ(staleFlags(*ws), kAllStale);
}

TEST(WorkspacePixelSize, ClearMarksAllStale) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.open();
    ASSERT_EQ(staleFlags(*ws), kNoneStale);
    ws->clearPixelSize();
    EXPECT_EQ(staleFlags(*ws), kAllStale);
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_NEAR(ws->pixelSizeMicrons(), kSlideMicrons, 1e-6);
    EXPECT_FALSE(storedOverride(*ws).has_value());
}

TEST(WorkspacePixelSize, ClearWithoutOverrideDoesNothing) {
    const Prepared t;
    prepareWorkspace(t, std::nullopt);
    WorkspacePtr ws = t.open();
    ws->clearPixelSize();
    EXPECT_EQ(staleFlags(*ws), kNoneStale);
    EXPECT_FALSE(ws->pixelSizeOverridden());
}

TEST(WorkspacePixelSize, InvalidValueChangesNothing) {
    const double invalid[] = {0.0, -1.0, std::nan(""), std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity()};
    for (const double value : invalid) {
        SCOPED_TRACE(value);
        {
            // Create: refused, and no store file (nor the directory) left behind.
            const Prepared t;
            EXPECT_THROW(t.create(value), InvalidArgumentError);
            EXPECT_FALSE(fs::exists(t.workspace));
        }
        {
            const Prepared t;
            prepareWorkspace(t, 0.25);
            EXPECT_THROW(t.open(value), InvalidArgumentError);
            // The writer lock was not left held, and nothing changed.
            WorkspacePtr ws = t.open();
            EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
            EXPECT_EQ(staleFlags(*ws), kNoneStale);
            EXPECT_EQ(statuses(*ws), (std::vector<StageStatus>{StageStatus::Complete, StageStatus::Complete}));
        }
    }
}

TEST(WorkspacePixelSize, InvalidValueMessageNamesTheValue) {
    const Prepared t;
    try {
        t.create(-1.0);
        FAIL() << "expected InvalidArgumentError";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("-1"), std::string::npos) << e.what();
    }
}

TEST(WorkspacePixelSize, ReadOnlyReportsOverride) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.openReadOnly();
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
    EXPECT_TRUE(ws->pixelSizeOverridden());
    EXPECT_THROW(ws->clearPixelSize(), IoError);
}

TEST(WorkspacePixelSize, ClearAfterCloseThrowsIoError) {
    const Prepared t;
    WorkspacePtr ws = t.create(0.25);
    ws->close();
    EXPECT_THROW(ws->clearPixelSize(), IoError);
}

namespace {

// Calls clearPixelSize() from inside the run's first progress report, while the stage run holds
// the workspace's run slot, and keeps what it threw.
class ClearDuringRun : public ProgressObserver {
public:
    explicit ClearDuringRun(Workspace& workspace) : workspace_(workspace) {}
    void onProgress(const char*, double, int64_t, int64_t) override {
        if (called_.exchange(true)) return;
        try {
            workspace_.clearPixelSize();
        } catch (const InvalidArgumentError& e) {
            message_ = e.what();
        }
    }
    bool called() const { return called_.load(); }
    const std::string& message() const { return message_; }

private:
    Workspace& workspace_;
    std::atomic<bool> called_{false};
    std::string message_;
};

PipelineSpec blobChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

}  // namespace

// The run slot is not reachable from tests, so a real stage run holds it: clearPixelSize() called
// from the run's own progress report is refused, and changes nothing.
TEST(WorkspacePixelSize, ClearRefusedWhileRunning) {
    const Prepared t;
    WorkspacePtr ws = t.create(0.25);
    const LayerId nuclei = ws->layerLifecycle().declareSemantic("nuclei", ws->layers().pixelLayer());
    StageDefinition def("nuclei");
    def.writesLayer(nuclei).pipeline(blobChain());
    const StageId id = ws->stages().declare(def);

    ClearDuringRun observer(*ws);
    StageRunner runner(*ws, id);
    runner.progress(&observer);
    runner.run();

    ASSERT_TRUE(observer.called());
    EXPECT_NE(observer.message().find("Workspace::clearPixelSize: a stage is running in this workspace"),
              std::string::npos)
        << observer.message();
    EXPECT_EQ(ws->stages().status(id), StageStatus::Complete);
    EXPECT_FALSE(ws->stages().isStale(id));
    EXPECT_TRUE(ws->pixelSizeOverridden());
    EXPECT_EQ(ws->pixelSizeMicrons(), 0.25);
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.25));
    // The slot was released when the run ended: clearing now works.
    ws->clearPixelSize();
    EXPECT_FALSE(ws->pixelSizeOverridden());
    EXPECT_TRUE(ws->stages().isStale(id));
}

TEST(WorkspacePixelSize, StoreFormatUnchanged) {
    {
        // The override is a meta row, never a table or column: a store holding one is still
        // format version 2.
        const Prepared t;
        WorkspacePtr ws = t.create(0.25);
        EXPECT_EQ(ws->store()->formatVersion(), 2);
    }
    // A new store without an override matches the frozen v2 snapshot (its meta key list
    // included, so the key is added only when an override is stored).
    const Prepared t;
    WorkspacePtr ws = t.create();
    EXPECT_EQ(ws->store()->formatVersion(), 2);
    golden::expectSchemaMatchesSnapshot(
        golden::schemaDump(fs::path(ws->store()->path())), "store-v2.schema.sql",
        "store-v2.schema.pixel-size.actual.sql",
        "store format v2 is frozen: the pixel-size override must not change the schema", golden::SchemaLines::All);
}

TEST(WorkspacePixelSize, StoreMethodsStoreReadAndClear) {
    const Prepared t;
    WorkspacePtr ws = t.create();
    Store& store = *ws->store();
    double value = -1.0;
    EXPECT_FALSE(store.pixelSizeOverrideMicrons(value));
    EXPECT_EQ(value, -1.0) << "unchanged when none is stored";
    store.setPixelSizeOverrideMicrons(0.125);
    EXPECT_TRUE(store.pixelSizeOverrideMicrons(value));
    EXPECT_EQ(value, 0.125);
    store.setPixelSizeOverrideMicrons(0.5);
    EXPECT_TRUE(store.pixelSizeOverrideMicrons(value));
    EXPECT_EQ(value, 0.5);
    store.clearPixelSizeOverride();
    EXPECT_FALSE(store.pixelSizeOverrideMicrons(value));
    store.clearPixelSizeOverride();  // none stored: not an error
    ws->close();
    EXPECT_THROW(store.setPixelSizeOverrideMicrons(0.5), IoError);
    EXPECT_THROW(store.clearPixelSizeOverride(), IoError);
    EXPECT_THROW(store.pixelSizeOverrideMicrons(value), IoError);
}

TEST(WorkspacePixelSize, ReadOnlyStoreRefusesWrites) {
    const Prepared t;
    prepareWorkspace(t, 0.25);
    WorkspacePtr ws = t.openReadOnly();
    EXPECT_THROW(ws->store()->setPixelSizeOverrideMicrons(0.5), IoError);
    EXPECT_THROW(ws->store()->clearPixelSizeOverride(), IoError);
    EXPECT_EQ(storedOverride(*ws), std::optional<double>(0.25));
}
