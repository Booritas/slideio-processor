#pragma once

/**
 * @file store_format.hpp
 * @brief storeFormatVersion: the store file format this library reads and writes.
 */

#include <slideio/processor/core/export.hpp>

#include <cstdint>

namespace slideio::processor {

/**
 * @brief The store file format version this library reads and writes.
 *
 * Version 3 is current: a new store is written as version 3, and Store::open accepts
 * versions 1, 2 and 3 and refuses any other. Version 2 added `stages.stale_since_ms`;
 * version 3 adds `stages.outcome` and `stages.counters` (SDS 03 §3.12) and the stored
 * status StageStatus::Cancelled. An older store is migrated in place by its first writable
 * open, version by version, each step in one durable transaction; a library that reads
 * only older versions then refuses it. A read-only open leaves an older store unchanged.
 *
 * Versions 1, 2 and 3 are frozen. Checked-in fixtures under `tests/storage/data/` hold
 * them. `store-v3.schema.sql` is the schema snapshot a fresh store must match, and a
 * migrated store too, apart from the three rtree shadow-table lines (`object_rtree_node`,
 * `_parent`, `_rowid`), which an older golden store keeps as its own SQLite wrote them;
 * `store-v3.golden.store` with its `store-v3.golden.store-rasters/` directory is a store
 * written by version 3 that must still open and read back. The `store-v1` and `store-v2`
 * files are the same for the older versions: each golden store must still open read-only,
 * unchanged, and is the input its migration is tested on. They are never regenerated: this
 * library no longer writes those versions. The v3 fixtures are written once by their
 * generator and never regenerated, except that a SQLite upgrade that changes the
 * snapshot's three rtree shadow-table `sql` lines calls for regenerating
 * `store-v3.schema.sql`, deliberately, with the diff reviewed; any schema change, additive
 * ones included, needs version 4 and a migration.
 * @return The format version, currently 3.
 * @par Thread-safety
 * ThreadSafe.
 * @par Requirements
 * UR-RES-12 (format versioning), UR-EXE-10
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS int32_t storeFormatVersion() noexcept;

}  // namespace slideio::processor
