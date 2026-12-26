// Requirements: UR-RES-12, UR-EXE-10
// Store format v3 (SDS 03 §3.12): v2 plus stages.outcome and stages.counters. Frozen as v1 and
// v2 are (ruling S53): a fresh store's schema must match the checked-in snapshot, and the
// checked-in golden store, written by v3, must still open and read back its content. A v1 or v2
// store opened writable is migrated, and then has the schema of a fresh v3 store, apart from the
// three rtree shadow-table sql lines (object_rtree_node, _parent and _rowid), which it keeps as
// its creator's SQLite wrote them, so that comparison skips them. The disabled generator writes
// the v3 fixtures; never run it once they are checked in. Only a SQLite upgrade may change the
// snapshot, and only those three lines; regenerate the snapshot then, deliberately.
#include "common/raw_sqlite.hpp"
#include "storage/detail/schema.hpp"
#include "storage/store_format_golden.hpp"
#include "storage/store_fixture.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/storage/store.hpp>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <filesystem>
#include <string>

using namespace slideio::processor;
using namespace slideio::processor::golden;

namespace {

constexpr const char* kSchemaFile = "store-v3.schema.sql";
constexpr const char* kSchemaActualFile = "store-v3.schema.actual.sql";
constexpr const char* kMigratedActualFile = "store-v3.schema.migrated.actual.sql";
constexpr const char* kMigratedV1ActualFile = "store-v3.schema.migrated-v1.actual.sql";
constexpr const char* kMigratedTwiceActualFile = "store-v3.schema.migrated-twice.actual.sql";
constexpr const char* kGoldenFile = "store-v3.golden.store";
constexpr const char* kV2GoldenFile = "store-v2.golden.store";
constexpr const char* kV1GoldenFile = "store-v1.golden.store";
constexpr const char* kFrozenMessage =
    "store format v3 is frozen: a schema change needs format_version 4 and a migration (SDS 03 §3.12)";
constexpr const char* kMigratedMessage =
    "a migrated store differs from a fresh v3 store: the migrations and the v3 DDL disagree (SDS 03 §3.12)";

}  // namespace

TEST(StoreFormatV3, SchemaMatchesTheFrozenSnapshot) {
    expectSchemaMatchesSnapshot(freshSchemaDump(), kSchemaFile, kSchemaActualFile, kFrozenMessage);
}

TEST(StoreFormatV3, MigratedV2SchemaMatchesTheV3Snapshot) {
    TempDirGuard dir("golden_v2_migrated");
    const std::filesystem::path copy = dir.path() / kV2GoldenFile;
    copyStore(dataDir() / kV2GoldenFile, copy);

    StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    EXPECT_EQ(store->formatVersion(), 3);
    expectGoldenContent(*store, 3, GoldenContent::V2);  // every outcome and counters is empty
    store->close();
    store.reset();

    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kMigratedActualFile, kMigratedMessage,
                                SchemaLines::WithoutRtreeShadowTables);
    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    EXPECT_EQ(reader->formatVersion(), 3);
    reader->close();
}

// One writable open takes a version 1 store through version 2 to version 3.
TEST(StoreFormatV3, MigratedV1StoreReachesVersionThree) {
    TempDirGuard dir("golden_v1_to_v3");
    const std::filesystem::path copy = dir.path() / kV1GoldenFile;
    copyStore(dataDir() / kV1GoldenFile, copy);

    StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    EXPECT_EQ(store->formatVersion(), 3);
    expectGoldenContent(*store, 3, GoldenContent::V1);
    store->close();
    store.reset();

    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kMigratedV1ActualFile, kMigratedMessage,
                                SchemaLines::WithoutRtreeShadowTables);
}

// A migration that fails leaves the store at version 2, throws IoError, and releases the writer
// lock: a column of the same name, added behind the library's back, makes it fail. With
// `counters` in the way the first ALTER TABLE succeeds and must be rolled back.
TEST(StoreFormatV3, FailedMigrationLeavesVersionTwo) {
    for (const std::string column : {"outcome", "counters"}) {
        SCOPED_TRACE(column);
        TempDirGuard dir("golden_v2_failed");
        const std::filesystem::path copy = dir.path() / kV2GoldenFile;
        copyStore(dataDir() / kV2GoldenFile, copy);
        rawExec(copy, ("ALTER TABLE stages ADD COLUMN " + column + " TEXT").c_str());

        EXPECT_THROW(Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration()), IoError);
        StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
        EXPECT_EQ(reader->formatVersion(), 2);
        reader->close();
        reader.reset();

        // With the obstacle gone, the lock is free and the migration runs.
        rawExec(copy, ("ALTER TABLE stages DROP COLUMN " + column).c_str());
        StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
        expectGoldenContent(*store, 3, GoldenContent::V2);
        store->close();
    }
}

// The migration reads the version again under the writer lock, as the v1 one does
// (test_store_format_v2.cpp): on a store already upgraded, a second run changes nothing.
TEST(StoreFormatV3, MigrationOfAnUpgradedStoreChangesNothing) {
    TempDirGuard dir("golden_v2_twice");
    const std::filesystem::path copy = dir.path() / kV2GoldenFile;
    copyStore(dataDir() / kV2GoldenFile, copy);

    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open_v2(copy.u8string().c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
    for (const bool expectUpgrade : {true, false}) {
        SCOPED_TRACE(expectUpgrade ? "first run" : "second run");
        ASSERT_EQ(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
        EXPECT_EQ(detail::migrateSchemaFromVersion2(db), expectUpgrade);
        ASSERT_EQ(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    }
    // Nor does the version 1 step touch it: another process may have run both.
    ASSERT_EQ(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_FALSE(detail::migrateSchemaFromVersion1(db));
    ASSERT_EQ(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);

    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kMigratedTwiceActualFile, kMigratedMessage,
                                SchemaLines::WithoutRtreeShadowTables);
    StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    expectGoldenContent(*store, 3, GoldenContent::V2);
    store->close();
}

// A handle that opened a version 2 store read-only keeps reading it as version 2 while a
// writable open migrates the store under it: outcome and counters still answer "".
TEST(StoreFormatV3, ReadOnlyV2HandleOutlivesAMigration) {
    TempDirGuard dir("golden_v2_reader");
    const std::filesystem::path copy = dir.path() / kV2GoldenFile;
    copyStore(dataDir() / kV2GoldenFile, copy);

    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    StageId seg;
    ASSERT_TRUE(reader->stageStates().find("seg", seg));
    EXPECT_STREQ(reader->stageStates().outcome(seg), "");
    EXPECT_STREQ(reader->stageStates().counters(seg), "");

    StorePtr writer = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    EXPECT_EQ(writer->formatVersion(), 3);
    writer->close();
    writer.reset();

    EXPECT_EQ(reader->formatVersion(), 2);
    EXPECT_STREQ(reader->stageStates().outcome(seg), "");
    EXPECT_STREQ(reader->stageStates().counters(seg), "");
    EXPECT_EQ(reader->stageStates().status(seg), StageStatus::Complete);
    reader->close();
}

TEST(StoreFormatV3, GoldenStoreStillOpens) {
    const std::filesystem::path golden = dataDir() / kGoldenFile;
    ASSERT_TRUE(std::filesystem::exists(golden)) << golden.u8string();
    TempDirGuard dir("golden_v3");
    const std::filesystem::path copy = dir.path() / kGoldenFile;
    copyStore(golden, copy);

    for (OpenMode mode : {OpenMode::ReadOnly, OpenMode::ReadWrite}) {
        SCOPED_TRACE(mode == OpenMode::ReadOnly ? "ReadOnly" : "ReadWrite");
        StorePtr store = Store::open(copy.u8string().c_str(), mode, Configuration());
        expectGoldenContent(*store, 3, GoldenContent::V3);
        store->close();
    }
}

// Writes both v3 fixtures into SLIDEIO_PROCESSOR_TEST_DATA_DIR. Never run it once they are
// checked in (see the top of this file); a version 4 writes store-v4.* fixtures of its own.
// Run: --gtest_also_run_disabled_tests --gtest_filter=StoreFormatV3.DISABLED_GenerateFixtures
TEST(StoreFormatV3, DISABLED_GenerateFixtures) {
    writeFile(dataDir() / kSchemaFile, freshSchemaDump());

    // Built in a temp directory and copied, so neither -wal, -shm nor -writer.lock reaches
    // the data directory.
    TempDirGuard dir("golden_v3_gen");
    const std::filesystem::path built = dir.path() / kGoldenFile;
    writeGoldenStore(built);
    const std::filesystem::path golden = dataDir() / kGoldenFile;
    removeStoreFiles(golden);
    copyStore(built, golden);
}
