// Requirements: UR-RES-12
// Store format v2 (SDS 03 §3.12): v1 plus stages.stale_since_ms. It is frozen (ruling S53), and
// this library no longer writes it: a fresh store is version 3, so the v2 generator is gone and
// the v2 fixtures can never be regenerated. The checked-in golden store, written by v2, must
// still match the v2 schema snapshot and open read-only without being changed, reading back its
// content. The version 1 to 2 migration step is tested here against that snapshot, apart from
// the three rtree shadow-table sql lines (object_rtree_node, _parent and _rowid), which a
// migrated store keeps as the v1 golden store's SQLite wrote them. A writable open goes on to
// version 3; test_store_format_v3.cpp tests that, with this golden store as its input.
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

constexpr const char* kSchemaFile = "store-v2.schema.sql";
constexpr const char* kSchemaActualFile = "store-v2.schema.actual.sql";
constexpr const char* kMigratedActualFile = "store-v2.schema.migrated.actual.sql";
constexpr const char* kMigratedTwiceActualFile = "store-v2.schema.migrated-twice.actual.sql";
constexpr const char* kGoldenFile = "store-v2.golden.store";
constexpr const char* kV1GoldenFile = "store-v1.golden.store";
constexpr const char* kFrozenMessage =
    "store format v2 is frozen: the v2 golden store no longer matches its snapshot (SDS 03 §3.12)";
constexpr const char* kMigratedMessage =
    "a v1 store migrated to version 2 no longer matches the v2 snapshot (SDS 03 §3.12)";

// Runs the version 1 to 2 step alone on the store at `path`: Store::open would go on to version 3.
bool migrateToVersion2(const std::filesystem::path& path) {
    sqlite3* db = nullptr;
    EXPECT_EQ(sqlite3_open_v2(path.u8string().c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
    EXPECT_EQ(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
    const bool upgraded = detail::migrateSchemaFromVersion1(db);
    EXPECT_EQ(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
    return upgraded;
}

}  // namespace

TEST(StoreFormatV2, SchemaMatchesTheFrozenSnapshot) {
    // Dumped from a copy: even a read-only SQLite open may leave -wal and -shm beside the file.
    TempDirGuard dir("golden_v2_schema");
    const std::filesystem::path copy = dir.path() / kGoldenFile;
    copyStore(dataDir() / kGoldenFile, copy);
    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kSchemaActualFile, kFrozenMessage);
}

TEST(StoreFormatV2, MigratedV1SchemaMatchesTheV2Snapshot) {
    TempDirGuard dir("golden_v1_migrated");
    const std::filesystem::path copy = dir.path() / kV1GoldenFile;
    copyStore(dataDir() / kV1GoldenFile, copy);

    EXPECT_TRUE(migrateToVersion2(copy));
    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kMigratedActualFile, kMigratedMessage,
                                SchemaLines::WithoutRtreeShadowTables);
    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    expectGoldenContent(*reader, 2, GoldenContent::V1);  // every staleSinceUnixMs is 0
    reader->close();
}

// A migration that fails leaves the store at version 1, throws IoError, and releases the
// writer lock: a column of the same name, added behind the library's back, makes it fail.
TEST(StoreFormatV2, FailedMigrationLeavesVersionOne) {
    TempDirGuard dir("golden_v1_failed");
    const std::filesystem::path copy = dir.path() / kV1GoldenFile;
    copyStore(dataDir() / kV1GoldenFile, copy);
    rawExec(copy, "ALTER TABLE stages ADD COLUMN stale_since_ms INTEGER");

    EXPECT_THROW(Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration()), IoError);
    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    EXPECT_EQ(reader->formatVersion(), 1);
    reader->close();
    reader.reset();

    // With the obstacle gone, the lock is free and the migration runs.
    rawExec(copy, "ALTER TABLE stages DROP COLUMN stale_since_ms");
    StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    expectGoldenContent(*store, 3, GoldenContent::V1);
    store->close();
}

// The migration reads the version again under the writer lock: Store::open reads version 1
// before it takes the lock, and another process may upgrade the store in between. Driven
// directly, as the race cannot be timed from a test: on a store already upgraded, a second
// run changes nothing and does not fail.
TEST(StoreFormatV2, MigrationOfAnUpgradedStoreChangesNothing) {
    TempDirGuard dir("golden_v1_twice");
    const std::filesystem::path copy = dir.path() / kV1GoldenFile;
    copyStore(dataDir() / kV1GoldenFile, copy);

    EXPECT_TRUE(migrateToVersion2(copy));
    EXPECT_FALSE(migrateToVersion2(copy));

    expectSchemaMatchesSnapshot(schemaDump(copy), kSchemaFile, kMigratedTwiceActualFile, kMigratedMessage,
                                SchemaLines::WithoutRtreeShadowTables);
    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    expectGoldenContent(*reader, 2, GoldenContent::V1);
    reader->close();
}

// A handle that opened a version 1 store read-only keeps reading it as version 1 while a
// writable open migrates the store under it: staleSinceUnixMs still answers 0.
TEST(StoreFormatV2, ReadOnlyV1HandleOutlivesAMigration) {
    TempDirGuard dir("golden_v1_reader");
    const std::filesystem::path copy = dir.path() / kV1GoldenFile;
    copyStore(dataDir() / kV1GoldenFile, copy);

    StorePtr reader = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    StageId seg;
    ASSERT_TRUE(reader->stageStates().find("seg", seg));
    EXPECT_EQ(reader->stageStates().staleSinceUnixMs(seg), 0);

    StorePtr writer = Store::open(copy.u8string().c_str(), OpenMode::ReadWrite, Configuration());
    EXPECT_EQ(writer->formatVersion(), 3);
    writer->close();
    writer.reset();

    EXPECT_EQ(reader->formatVersion(), 1);
    EXPECT_EQ(reader->stageStates().staleSinceUnixMs(seg), 0);
    EXPECT_EQ(reader->stageStates().status(seg), StageStatus::Complete);
    reader->close();
}

TEST(StoreFormatV2, GoldenStoreStillOpens) {
    const std::filesystem::path golden = dataDir() / kGoldenFile;
    ASSERT_TRUE(std::filesystem::exists(golden)) << golden.u8string();
    TempDirGuard dir("golden_v2");
    const std::filesystem::path copy = dir.path() / kGoldenFile;
    copyStore(golden, copy);

    StorePtr store = Store::open(copy.u8string().c_str(), OpenMode::ReadOnly, Configuration());
    expectGoldenContent(*store, 2, GoldenContent::V2);
    store->close();
    store.reset();
    const std::string original = readFile(golden);
    ASSERT_FALSE(original.empty());
    EXPECT_TRUE(readFile(copy) == original) << "a read-only open changed the v2 store";
}
