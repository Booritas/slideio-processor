#include "storage/detail/schema.hpp"

#include "storage/detail/sqlite.hpp"
#include "storage/detail/store_impl.hpp"

#include <slideio/processor/config/standard_vocabulary.hpp>
#include <slideio/processor/storage/store_format.hpp>
#include <slideio/processor/storage/types.hpp>

namespace slideio::processor::detail {

namespace {

// Bounding boxes are int64 and half-open: [min_x, max_x) x [min_y, max_y).
constexpr const char* kDdl = R"sql(
CREATE TABLE meta(
    key   TEXT PRIMARY KEY,
    value
) WITHOUT ROWID;

CREATE TABLE layers(
    id             INTEGER PRIMARY KEY,
    name           TEXT    NOT NULL UNIQUE,
    kind           INTEGER NOT NULL,
    parent_id      INTEGER REFERENCES layers(id),
    depth          INTEGER NOT NULL,
    dropped        INTEGER NOT NULL DEFAULT 0,
    analysis_level INTEGER NOT NULL DEFAULT 0,
    -- Set by the first ObjectWriter commit into the layer, never cleared (ruling S16).
    ever_populated       INTEGER NOT NULL DEFAULT 0,
    dropped_object_count INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE labels(
    id           INTEGER PRIMARY KEY,
    name         TEXT    NOT NULL,
    origin       INTEGER NOT NULL,
    ontology_ref TEXT    NOT NULL DEFAULT ''
);

-- stale_since_ms (version 2) is written as kAddStaleSinceColumn's ALTER TABLE leaves it in
-- a migrated version 1 store, so both hold the same sqlite_master sql: SQLite inserts ", "
-- and the column definition before the closing parenthesis. 0: not stale, or not known.
-- outcome and counters (version 3) follow in the same form, as kAddOutcomeColumn and then
-- kAddCountersColumn leave them in a migrated version 2 store. '': none recorded.
CREATE TABLE stages(
    id                INTEGER PRIMARY KEY,
    name              TEXT    NOT NULL UNIQUE,
    status            INTEGER NOT NULL DEFAULT 0,
    stale             INTEGER NOT NULL DEFAULT 0,
    configuration     TEXT    NOT NULL DEFAULT '',
    completed_at_ms   INTEGER NOT NULL DEFAULT 0
, stale_since_ms INTEGER NOT NULL DEFAULT 0, outcome TEXT NOT NULL DEFAULT '', counters TEXT NOT NULL DEFAULT '');

CREATE TABLE stage_deps(
    stage_id      INTEGER NOT NULL REFERENCES stages(id),
    depends_on_id INTEGER NOT NULL REFERENCES stages(id),
    PRIMARY KEY(stage_id, depends_on_id)
) WITHOUT ROWID;

CREATE TABLE stage_layers(
    layer_id INTEGER NOT NULL REFERENCES layers(id),
    stage_id INTEGER NOT NULL REFERENCES stages(id),
    PRIMARY KEY(layer_id, stage_id)
) WITHOUT ROWID;

CREATE TABLE objects(
    rowid     INTEGER PRIMARY KEY,
    layer_id  INTEGER NOT NULL REFERENCES layers(id),
    anchor_id INTEGER NOT NULL,
    stage_id  INTEGER NOT NULL REFERENCES stages(id),
    label_id  INTEGER REFERENCES labels(id),
    min_x     INTEGER NOT NULL,
    min_y     INTEGER NOT NULL,
    max_x     INTEGER NOT NULL,
    max_y     INTEGER NOT NULL,
    geometry  BLOB    NOT NULL,
    UNIQUE(layer_id, anchor_id)
);
CREATE INDEX objects_stage ON objects(stage_id);

CREATE VIRTUAL TABLE object_rtree USING rtree(rowid, min_x, max_x, min_y, max_y);

CREATE TABLE measurement_names(
    id   INTEGER PRIMARY KEY,
    name TEXT    NOT NULL UNIQUE
);

CREATE TABLE measurements(
    object_rowid INTEGER NOT NULL REFERENCES objects(rowid),
    ordinal      INTEGER NOT NULL,
    name_id      INTEGER NOT NULL REFERENCES measurement_names(id),
    value        REAL    NOT NULL,
    unit         INTEGER NOT NULL,
    PRIMARY KEY(object_rowid, ordinal)
) WITHOUT ROWID;

-- One parent per child, store-wide (ruling S18).
CREATE TABLE parent_edges(
    child_rowid  INTEGER PRIMARY KEY REFERENCES objects(rowid),
    parent_rowid INTEGER NOT NULL REFERENCES objects(rowid),
    stage_id     INTEGER NOT NULL REFERENCES stages(id)
) WITHOUT ROWID;
CREATE INDEX parent_edges_parent ON parent_edges(parent_rowid);

-- Keyed by ObjectId, not rowid: rows outlive a dropped primitive layer (ruling S18).
CREATE TABLE derived_from(
    derived_layer    INTEGER NOT NULL,
    derived_anchor   INTEGER NOT NULL,
    primitive_layer  INTEGER NOT NULL,
    primitive_anchor INTEGER NOT NULL,
    stage_id         INTEGER NOT NULL REFERENCES stages(id),
    PRIMARY KEY(derived_layer, derived_anchor, primitive_layer, primitive_anchor, stage_id)
) WITHOUT ROWID;
CREATE INDEX derived_from_primitive ON derived_from(primitive_layer, primitive_anchor);

-- Labels and measurements asserted about existing objects (ruling S22).
CREATE TABLE label_assertions(
    object_rowid INTEGER NOT NULL REFERENCES objects(rowid),
    stage_id     INTEGER NOT NULL REFERENCES stages(id),
    label_id     INTEGER NOT NULL REFERENCES labels(id),
    PRIMARY KEY(object_rowid, stage_id, label_id)
) WITHOUT ROWID;

CREATE TABLE measurement_assertions(
    object_rowid INTEGER NOT NULL REFERENCES objects(rowid),
    stage_id     INTEGER NOT NULL REFERENCES stages(id),
    name_id      INTEGER NOT NULL REFERENCES measurement_names(id),
    value        REAL    NOT NULL,
    unit         INTEGER NOT NULL,
    PRIMARY KEY(object_rowid, stage_id, name_id)
) WITHOUT ROWID;

-- A raster row names its file, never a path (ruling S44). Every column from
-- writer_stage_id on describes the published file, and is cleared with it.
CREATE TABLE rasters(
    id              INTEGER PRIMARY KEY,
    name            TEXT    NOT NULL UNIQUE,
    data_type       INTEGER NOT NULL,
    plane_count     INTEGER NOT NULL,
    compression     INTEGER NOT NULL,
    description     TEXT    NOT NULL DEFAULT '',
    writer_stage_id INTEGER REFERENCES stages(id),
    level           INTEGER NOT NULL DEFAULT 0,
    scale_x         REAL    NOT NULL DEFAULT 0,
    scale_y         REAL    NOT NULL DEFAULT 0,
    width           INTEGER NOT NULL DEFAULT 0,
    height          INTEGER NOT NULL DEFAULT 0,
    file_name       TEXT,
    bytes           INTEGER NOT NULL DEFAULT 0,
    populated       INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX rasters_writer ON rasters(writer_stage_id);

CREATE TABLE events(
    seq          INTEGER PRIMARY KEY AUTOINCREMENT,
    kind         INTEGER NOT NULL,
    stage_id     INTEGER,
    layer_id     INTEGER,
    label_id     INTEGER,
    object_count INTEGER NOT NULL DEFAULT 0,
    min_x        INTEGER NOT NULL DEFAULT 0,
    min_y        INTEGER NOT NULL DEFAULT 0,
    max_x        INTEGER NOT NULL DEFAULT 0,
    max_y        INTEGER NOT NULL DEFAULT 0,
    stage_status INTEGER,
    timestamp_ms INTEGER NOT NULL,
    raster_id    INTEGER
);
)sql";

// The version 1 to 2 migration. kDdl's stages table holds the text this leaves.
constexpr const char* kAddStaleSinceColumn =
    "ALTER TABLE stages ADD COLUMN stale_since_ms INTEGER NOT NULL DEFAULT 0";

// The version 2 to 3 migration, in this order. kDdl's stages table ends with the text these leave.
constexpr const char* kAddOutcomeColumn = "ALTER TABLE stages ADD COLUMN outcome TEXT NOT NULL DEFAULT ''";
constexpr const char* kAddCountersColumn = "ALTER TABLE stages ADD COLUMN counters TEXT NOT NULL DEFAULT ''";

} // namespace

void createSchema(sqlite3* db, const char* provenanceJson, const char* storeUuid) {
    exec(db, kDdl);

    Statement pixel(db, "INSERT INTO layers(id, name, kind, parent_id, depth) VALUES (?, ?, ?, NULL, 0)");
    pixel.bindInt64(1, kPixelLayerId);
    pixel.bindText(2, kPixelLayerName);
    pixel.bindInt64(3, static_cast<int64_t>(LayerKind::Semantic));
    pixel.run();

    // The ten standard labels, ids 1..10. The table is authoritative for names from here on.
    const StandardVocabulary& standard = StandardVocabulary::instance();
    Statement label(db, "INSERT INTO labels(id, name, origin, ontology_ref) VALUES (?, ?, ?, ?)");
    for (int32_t i = 0; i < standard.labelCount(); ++i) {
        const LabelId id = standard.labelAt(i);
        label.bindInt64(1, id.value());
        label.bindText(2, standard.labelName(id));
        label.bindInt64(3, static_cast<int64_t>(LabelOrigin::Standard));
        label.bindText(4, standard.ontologyRef(id));
        label.run();
        label.reset();
    }

    StoreImpl::setMetaInt64(db, kMetaFormatVersion, storeFormatVersion());
    StoreImpl::setMetaInt64(db, kMetaVocabularyVersion, standardVocabularyVersion());
    StoreImpl::setMetaText(db, kMetaProvenance, provenanceJson);
    StoreImpl::setMetaInt64(db, kMetaImportPolicy, static_cast<int64_t>(ImportPolicy::Strict));
    // Nothing is truncated yet: every sequence (they start at 1) is retained.
    StoreImpl::setMetaInt64(db, kMetaJournalTruncatedBelow, 1);
    StoreImpl::setMetaText(db, kMetaStoreUuid, storeUuid);
    StoreImpl::setMetaInt64(db, kMetaLayersRevision, 0);
    StoreImpl::setMetaInt64(db, kMetaRastersRevision, 0);
}

bool migrateSchemaFromVersion1(sqlite3* db) {
    // The caller read version 1 before it held the writer lock; another writer may have
    // upgraded the store in between, to version 2 or on to 3.
    const std::optional<int64_t> version = StoreImpl::metaInt64(db, kMetaFormatVersion);
    if (version == std::optional<int64_t>(2) || version == std::optional<int64_t>(3)) return false;
    exec(db, kAddStaleSinceColumn);
    StoreImpl::setMetaInt64(db, kMetaFormatVersion, 2);
    return true;
}

bool migrateSchemaFromVersion2(sqlite3* db) {
    // As above: another writer may have upgraded the store in between.
    if (StoreImpl::metaInt64(db, kMetaFormatVersion) == std::optional<int64_t>(3)) return false;
    exec(db, kAddOutcomeColumn);
    exec(db, kAddCountersColumn);
    StoreImpl::setMetaInt64(db, kMetaFormatVersion, 3);
    return true;
}

namespace {

void bumpRevision(sqlite3* db, const char* key) {
    Statement bump(db, "INSERT INTO meta(key, value) VALUES (?, 1) ON CONFLICT(key) DO UPDATE SET value = value + 1");
    bump.bindText(1, key);
    bump.run();
}

} // namespace

void bumpLayersRevision(sqlite3* db) { bumpRevision(db, kMetaLayersRevision); }

void bumpRastersRevision(sqlite3* db) { bumpRevision(db, kMetaRastersRevision); }

} // namespace slideio::processor::detail
