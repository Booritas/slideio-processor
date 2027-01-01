# SDS 03 — `storage`

**Module:** `storage` · **Library:** `slideio-processor-data` · **Depends on:** `core`, `config`

The store file and everything durable in it: objects, edges, layers, labels,
stage state, provenance, and the event journal. Implements `core`'s
`ObjectSink`, `ObjectSource` and `Cursor`.

This is the module a viewer process links without OpenCV (design 5.1), and the
largest public surface in the library.

Conventions in [00-conventions.md](00-conventions.md).

**The module ships in three parts.** The first delivers the store file, the
layer and vocabulary registries, objects, stage state and the journal (3.1–3.5,
3.9, 3.10, 3.10a). The second adds edges, annotations, GeoJSON import,
primitive-layer drop and the effective-label raster source (3.6, 3.7, 3.11);
the third adds rasters (3.8). `Store` declares only the accessors whose classes
exist, so `edges()` and `annotations()` arrived with the second part and
`rasters()` with the third.

**The module is complete; formats v1 and v2 are frozen and migrated, and v3 is current.** Each part added its tables
to the same creation DDL and `format_version` stayed 1 throughout; the third part
closed it. Version 1 has been frozen since; the next schema change after version 3,
additive ones included, needs `format_version` 4 and a migration. Two checked-in fixtures under
`tests/storage/data/` hold v1 (ruling S53). `store-v1.schema.sql` is a snapshot of
every `sqlite_master` row and of the `meta` keys, which the v1 golden store must
match. `store-v1.golden.store`, with its `store-v1.golden.store-rasters/`
directory, is a store written by v1 that must still open `ReadOnly`, unchanged,
and read back its content; it catches a change that would leave stores already
written unreadable. The v1 fixtures are never regenerated. **Version 2** is frozen
the same way (3.12, "Version 2"): `store-v2.golden.store` must match
`store-v2.schema.sql` and open `ReadOnly`, unchanged. **Format version 3 is
current** (3.12, "Version 3"): a fresh store is version 3 and must match
`store-v3.schema.sql`, `store-v3.golden.store` must open and read back, and the
v1 and v2 golden stores are the inputs the migrations are tested on. The library
no longer writes versions 1 and 2, so their generators are gone.
A SQLite upgrade may change the three R\*Tree shadow-table `sql` lines of the
current snapshot (`object_rtree_node`, `_parent` and `_rowid`); that snapshot is
then regenerated, deliberately.
**A store created before the second part lacks its tables and the two new
`layers` columns, and one created before the third lacks the raster tables, the
`events.raster_id` column and the `rasters_revision` meta key. Such a store is a
development artefact and is unsupported: its `format_version` is still 1, so
`open` does not refuse it, and nothing migrates it.** Freezing earlier would have
meant designing the later tables before their designs existed.

**Rulings of the second part.** Where this document states a rule that the
second part's design settled, the rule is stated under the section it affects:
the label raster (3.7), primitive-layer drop (3.3), the edge and annotation
tables, cardinality, validation, visibility and events (3.6, 3.7), what each
delete removes (3.7), the query filters over the new tables (3.5), GeoJSON
import (3.11) and the schema (3.12). Two seams are library-internal and not
API: `detail::trackForCloseTesting`, a test-only exported function, and
`detail::storeImplOf`, which is not exported and which `GeoJsonImporter` uses
to register imported labels. Both are befriended by `Store`.

---

## 3.1 Enumerations — `storage/types.hpp`

```cpp
enum class OpenMode : int32_t {
    ReadOnly,        // no writer; safe alongside another process's writer
    ReadWrite,       // exclusive writer; readers may attach concurrently
    CreateNew        // creates the store; fails if the path exists
};

enum class LayerKind     : int32_t { Semantic, Primitive };
enum class LabelOrigin   : int32_t { Standard, WorkspaceLocal, ImportRegistered };
enum class ImportPolicy  : int32_t { Strict, Permissive };
enum class ImportKind    : int32_t { GeoJson, LabelMask };   // an import stage's file (04 4.2)
enum class StageStatus   : int32_t { Pending, Running, Complete, Failed, Cancelled };

enum class EventKind : int32_t {
    LayerDeclared, ObjectsAdded, EdgesAsserted, ObjectsAnnotated,
    LabelAdded, StageStateChanged, StageDiscarded, LayerDropped,
    RasterDeclared, RasterWritten, RasterDropped
};
```

Every enumerator value is persisted in the store file, so none is ever
renumbered and new enumerators are appended only at the end. `EventKind`
already lists the kinds of all three parts, so the journal's encoding does not
change when edges and rasters arrive.

## 3.2 Store — `storage/store.hpp`

```cpp
class Store;
using StorePtr = std::shared_ptr<Store>;

class Store {
public:
    static StorePtr open(const char* path, OpenMode mode,
                         const Configuration& configuration);
    ~Store();                                  // calls close(); logs and swallows
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // These five still answer after close().
    const char* path() const noexcept;
    int32_t     formatVersion() const noexcept;
    OpenMode    mode() const noexcept;
    bool        isReadOnly() const noexcept;
    bool        isOpen() const noexcept;     // false once close() has run

    Provenance provenance() const;
    void       setProvenance(const Provenance& provenance);

    /// The level-0 pixel size override (meta key `pixel_size_override_um`), if stored.
    bool       pixelSizeOverrideMicrons(double& micrometres) const;
    void       setPixelSizeOverrideMicrons(double micrometres);
    void       clearPixelSizeOverride();

    EventJournal&             events() noexcept;
    LayerRegistry&            layers() noexcept;
    const LayerRegistry&      layers() const noexcept;
    RasterRegistry&           rasters() noexcept;            // 3.8
    const RasterRegistry&     rasters() const noexcept;
    VocabularyRegistry&       vocabulary() noexcept;
    const VocabularyRegistry& vocabulary() const noexcept;
    ObjectStore&              objects() noexcept;
    StageStateReader&         stageStates() noexcept;
    StageStateWriter&         stageStateWriter() noexcept;   // 3.10a
    EdgeStore&                edges() noexcept;              // 3.6
    AnnotationStore&          annotations() noexcept;        // 3.7

    /// Flushes pending batches and releases every connection and the writer
    /// lock. Idempotent. Errors during teardown are reported here rather than
    /// in the destructor.
    void close();
};

int32_t storeFormatVersion() noexcept;   // storage/store_format.hpp; returns 3
```

**Thread-safety:** ThreadSafe. All methods callable from any thread with no
external locking. Sub-object references remain valid while the store lives and
usable until `close()`.
**Requirements:** UR-RES-12, UR-BLD-5, UR-OBS-1, UR-RES-11, decision 4.

`open` gates on the format version and throws `StoreFormatError` naming both
the store's version and the library's when they are incompatible, rather than
misreading the file (UR-RES-12). Versions 1, 2 and 3 are accepted; any other is
refused, the message saying this library reads version 3 and upgrades versions
1 and 2. A writable open of a version 1 or 2 store upgrades it first (3.12).
A file that is not a SQLite database, or has no `meta` table, is refused the
same way with store version 0.

**Modes.** `CreateNew` creates the file and throws `IoError` if the path
exists. `ReadWrite` and `ReadOnly` require an existing file and throw `IoError`
naming the store by its role and its path if it is missing. `mode()` returns the mode passed in, and
`isReadOnly()` is true only for `ReadOnly`. A null or empty path, or a value
outside `OpenMode`, throws `InvalidArgumentError`. Every mutating call on a
`ReadOnly` store throws `IoError` naming the store (with its path) and the word `read-only`.

**After `close()`**, `path()`, `formatVersion()`, `mode()` and `isReadOnly()`
still answer, and every throwing member throws `IoError` containing `store is
closed`. **The `noexcept` members of the registries are the exception**:
`count()`, `find()`, `exists()`, `isDropped()`, `isRecognised()`,
`coarsestAnalysisLevel()`, `recordedStandardVersion()` and `importPolicy()`
cannot throw, so on a closed store, or when SQLite fails, they return the
documented fallback — 0, `false` or the default — instead. Each header states
its fallback. Dropping `noexcept` instead would have changed every one of these
signatures for a state a caller reaches only by misuse.

**`close()` flushes live writers before it closes.** Every live
`ObjectWriter`, `EdgeWriter` and `AnnotationWriter` commits what it holds
pending, as by its own `flush()`; every writer is tried and the first failure is
then reported, and the store is closed either way. Object writers flush before
edge and annotation writers, whatever order they were made in, so pending edges
and annotations may reference objects still pending in an object writer. **A
live `RasterWriter` is the exception: `close()` abandons it, deleting its spool
and any partial file and publishing nothing (3.8).** From the moment `close()`
begins, `ObjectWriter::emit` (and `RasterWriter::writeTile` and `flush`) is
refused with `IoError` "store is closed" rather than accepted and silently lost
behind the final flush. A writer or cursor used afterwards throws `IoError`. The
destructor calls `close()`, logs any error at `Error`, and swallows it.

**The pixel size override is one `meta` row (UR-SEG-6).** The key is
`pixel_size_override_um`, a REAL in micrometres, written by
`setPixelSizeOverrideMicrons` (replacing any stored value) and removed by
`clearPixelSizeOverride` (nothing to do when absent). `pixelSizeOverrideMicrons(double&)`
returns true and fills the argument when the key is present, and leaves the argument
unchanged otherwise; a store written before the key existed has none. A row in an existing
table, not a schema change, so `storeFormatVersion()` stays 2, and a library older than
the key ignores it. The setters are non-durable write transactions, so they join a
`StageStateWriter::Batch` begun on the calling thread (`Workspace` marks the stages stale in
the same transaction, 4.1). They do not validate the value: `Workspace` checks it first. All
three throw `IoError` when the store is closed or SQLite fails (a failed write leaves the
stored value unchanged), and the setters also when it is read-only. ThreadSafe, as the rest
of `Store`. The setters are `Workspace`'s writes, documented as such: they change the row only,
mark no stage stale, and an open `Workspace` keeps reporting the value it read at its open, so
a caller changes the override through `Workspace::open`/`create` with a value or
`Workspace::clearPixelSize()` (4.1), never through these directly. **Requirements:** UR-SEG-6.

**`provenance()` returns the stored record, not the reader's.** `meta`
holds `Provenance::toJson`, written at creation from a default `Provenance()`
— so it carries the creating library's version and the creation time — and
replaced by `setProvenance`. `provenance()` parses it and returns
`Provenance::restored(...)` (`01-core.md` 1.13), so the library version and
creation time are the persisted ones rather than the reading library's and the
time of the read (UR-RES-11). An unreadable record throws `InternalError`
naming the store (with its path), the parse offset and the record size, but never the
record's text, which carries the slide identifier.

**Connections.** WAL mode, `synchronous=NORMAL`, `foreign_keys=ON`,
`busy_timeout=5000`. There is one write connection, guarded by a mutex, and
every write transaction runs on it. A `NORMAL` commit is atomic but may be
rolled back by a power loss or an OS crash; that is harmless while the store
holds everything it names. The two transactions after whose commit files are
deleted — a raster's publish and `discardRasterOfStage` (3.8) — therefore run
with `synchronous=FULL`, set on the write connection before `BEGIN` and restored
to `NORMAL` after `COMMIT` or `ROLLBACK`, under the write mutex. That costs one
more sync of the WAL per publish or discard. Read connections come from a pool: a point
read checks one out for the call, and an object cursor checks one out for its
lifetime and holds one read transaction, so it sees a single snapshot and never
a partially applied batch. That is what makes UR-OBS-1 achievable: a `ReadOnly`
store in a viewer process reads concurrently with a `ReadWrite` store in a
script process, neither blocking the other. SQLite is linked privately and
never exported; on Linux its symbols are hidden from the shared library, so it
cannot interpose on the copy SlideIO's converter carries, or be interposed by it.

### The writer lock

`ReadWrite` and `CreateNew` take an exclusive writer lock: a file at
`<path>-writer.lock` holding the owner's process id as decimal text, locked
with `LockFileEx` on Windows and `flock(LOCK_EX | LOCK_NB)` on POSIX, and held
until `close()`. A second writer throws `IoError` naming the store (with its path) and, when
the lock file's text parses, `process <pid>` — concurrent writers remain out of
scope (Assumption 6, §15). Both platforms lock per handle, so a second
`ReadWrite` open in the same process fails the same way. `ReadOnly` takes no
lock.

- **A lock counts only on the file the path still names.** A handle opened
  just before another holder removed its lock file could otherwise lock the
  removed file while a later opener locks a new one. `open` therefore checks
  the locked file's identity (inode, or volume serial and file index) against
  the path and retries, up to eight times; a refusal on a file the path no
  longer names is retried the same way rather than reported as a writer.
- **The lock file is not removed on a normal close.** Removing it would race
  with a process that has just opened it. Only a failed `CreateNew` removes
  its own lock file, while still holding the lock.
- **`CreateNew` racing another creator reports "already exists"** and leaves
  that store and its lock file untouched. Whichever creator takes the lock
  rechecks the path; a creator that finds the store already made, or cannot
  inspect the path, never removes files, because they may be the other
  creator's store.
- **Stores on network shares are not supported for writing.** The identity
  check relies on local-filesystem file identity. On a Windows volume without
  POSIX delete semantics a removed lock file stays delete-pending; reopening it
  fails and `open` throws, which fails safe and never yields two writers.

**Error messages name the store by its role and its path** (SDS 00 "Paths in
diagnostics"), so paths appear in exceptions and logs. Callers should keep
patient identifiers out of store paths and file names (HIPAA, GDPR).

## 3.3 Layer registry — `storage/layer_registry.hpp`

```cpp
class LayerRegistry {
public:
    ~LayerRegistry();
    LayerRegistry(const LayerRegistry&) = delete;
    LayerRegistry& operator=(const LayerRegistry&) = delete;

    /// Declares a semantic layer beneath `parent`. Pass pixelLayer() for a
    /// layer rooted directly at the pixel layer. Branching is permitted.
    LayerId declareSemantic(const char* name, LayerId parent);
    LayerId declarePrimitive(const char* name);

    LayerId pixelLayer() const noexcept;                 // LayerId(1)

    int32_t count() const noexcept;
    LayerId at(int32_t index) const;
    bool    find(const char* name, LayerId& out) const noexcept;

    const char* name(LayerId layer) const;
    LayerKind   kind(LayerId layer) const;
    bool        exists(LayerId layer) const noexcept;

    // Semantic hierarchy. Throw InvalidArgumentError for primitive layers.
    LayerId parent(LayerId layer) const;
    int32_t depth(LayerId layer) const;
    int32_t childCount(LayerId layer) const;
    LayerId childAt(LayerId layer, int32_t index) const;

    /// True if `ancestor` is a proper ancestor of `descendant` — that is, if
    /// `descendant` lies strictly above `ancestor` in the hierarchy, at any
    /// distance. The predicate UR-RES-14 edges are validated against.
    bool isAbove(LayerId descendant, LayerId ancestor) const;

    bool isDropped(LayerId layer) const noexcept;

    /// Drops a primitive layer: deletes its objects, keeps the layer (3.3).
    /// InvalidArgumentError for a semantic, pixel or unknown layer; IoError on
    /// a ReadOnly store. Dropping a dropped layer is a no-op with no event.
    void dropPrimitive(LayerId layer);

    /// True once any ObjectWriter commit put a row in the layer; never cleared.
    bool wasEverPopulated(LayerId layer) const noexcept;

    /// How many objects dropPrimitive() deleted; 0 for a layer never dropped.
    int64_t droppedObjectCount(LayerId layer) const noexcept;

    /// Stages declared to write this layer, queryable before any stage runs.
    int32_t writerStageCount(LayerId layer) const;
    StageId writerStageAt(LayerId layer, int32_t index) const;

    /// The coarsest pyramid level any stage used to write this layer; 0 for a
    /// layer written only at full resolution, by import, or not yet written.
    /// Geometry in this layer carries level-0 coordinates whose precision is
    /// that of this level.
    int32_t coarsestAnalysisLevel(LayerId layer) const noexcept;

    /// Records the level a stage analysed at. Called by the framework when a
    /// writing stage completes; keeps the maximum over all writers.
    void recordAnalysisLevel(LayerId layer, int32_t level);
};
```

**Thread-safety:** ThreadSafe; declarations are serialised with every other
write. **Requirements:** UR-STG-10, UR-RES-13, UR-RES-14, UR-STG-12, UR-SEG-4,
UR-IMG-4.

**Ids and names.** `pixelLayer()` is `LayerId(1)`, named `pixel`, semantic,
depth 0, with an invalid parent; it exists from the moment the store is
created. Declared layers number from 2 upward in declaration order, and `at`
lists them in ascending id. Names are unique across all layers and compared
exactly, with no case folding. A null or empty name, a duplicate, or `pixel`
throws `InvalidArgumentError` naming it, and `declareSemantic` requires an
existing, semantic, undropped parent. `at`, `name`, `kind` and `parent` on an
unknown id throw `InvalidArgumentError`, and so does `isAbove` when either
layer is primitive or unknown. `writerStageAt` lists stages in ascending id.
A `ReadOnly` store sees layers a writer in another process declares later.

`isDropped` reads a stored flag. Only a primitive layer is ever dropped, and a
drop keeps the layer row, so ids and positions stay stable and the name pointers
`name` returns stay valid.

**Primitive-layer drop (UR-STG-12, UR-RES-16).** `dropPrimitive` runs one write
transaction that deletes the layer's `measurements`, `label_assertions`,
`measurement_assertions`, `object_rtree` and `objects` rows, sets
`layers.dropped = 1` and `layers.dropped_object_count = n`, and appends a
`LayerDropped` event (layer set; count 0 and an empty bounding box, as for every
kind but the batch kinds, 3.9). A primitive layer has no parent edges, since 3.6
forbids them, so none is deleted.

- **`derived_from` rows are kept.** `EdgeStore::originsOf` inner-joins existing
  objects, so a derived object reports no origins, and `derivedFromEdgeCount()`
  still counts the rows. They can never resolve again, because `emit` refuses a
  dropped layer. `EdgeStore::derivedFrom(p)` for a primitive `p` that no longer
  exists is empty, symmetric with `originsOf`: a query about a deleted object
  does not answer as if it existed.
- **Nothing is marked stale.** Derived objects stay complete and queryable.
- **Errors.** `InvalidArgumentError` naming the layer for a semantic, pixel or
  unknown layer; `IoError` on a `ReadOnly` store. Dropping a dropped layer is a
  no-op with no event.
- **Populated tracking.** `wasEverPopulated` reads `layers.ever_populated`, which
  an `ObjectWriter` commit sets, in its own transaction, for each layer that
  received at least one row. `discardStage` never clears it. `droppedObjectCount`
  is the number of objects the drop deleted. Both return false or 0 for an
  unknown layer.
- **Pending writes.** An `ObjectWriter` holding pending objects for the layer
  fails at commit with `InvalidArgumentError` naming the dropped layer, and
  nothing reappears (3.5).
- **Not yet delegated.** `workspace`'s `LayerLifecycle` is not built yet, so
  nothing in the library yet calls `dropPrimitive` on a user's behalf; the three
  methods are the storage half. The acceptance at the reference object count
  (10 million superpixels) is a manual performance check, not a unit test, and
  has not been run; the unit tests drop 50,000 objects.

**The layer cache is keyed on a revision counter.** `meta.layers_revision` is
bumped, inside the transaction, by every mutation of `layers` (declaration,
level recording, populated tracking and drop), and the registry reloads its
cache when the stored value differs from the one it loaded. A row count would
miss a drop, which changes no count.

Semantic layers form a branching tree rooted at the pixel layer — `vessels` and
`glands` may both sit above `tissue` without relating to each other.
`declarePrimitive` takes a name alone: primitive layers are arbitrary, any
number, in no order, outside the hierarchy.

`declareSemantic` and `declarePrimitive` append a `LayerDeclared` event to the
journal in the same transaction, so a subscribed viewer learns of a new layer
as it is declared (UR-OBS-5).

**`coarsestAnalysisLevel` is how a consumer learns what a boundary is worth.**
UR-SEG-4 puts every polygon in level-0 coordinates, and UR-IMG-4 requires
reading from the coarsest level that satisfies the request — so a `tissue`
layer detected at level 4 stores level-0 integers whose true precision is ±16
level-0 pixels. The coordinates look exact and are not, and nothing else in the
store says so. The level was always *recoverable* — it sits in the operation's
parameter bag, inside the `PipelineSpec`, inside the stage's configuration JSON
— but a viewer asking "how sharp is this outline?" should not have to parse a
stage record to find out, and the mask dilation of `04-workspace.md` 4.4 needs
the number directly.

It is the **maximum** over all writers, not the last one: a layer filled by a
level-4 detection stage and by a hand-drawn import is only as precise as its
coarsest contributor, and a bound that is sometimes optimistic is worse than
no bound. Levels are recorded on stage completion, so the value is 0 until
something has actually run — which is correct, not a placeholder, since an
empty layer has no geometry to qualify.

This records precision; it does not improve it. A level-4 contour mapped to
level 0 is a staircase with 16-pixel treads, and no later stage can recover
what was never sampled.

`recordAnalysisLevel` throws `InvalidArgumentError` for a negative level or an
unknown layer. `coarsestAnalysisLevel` of an unknown layer is 0, like that of
an unwritten one.

Writing an object to an undeclared layer throws `InvalidArgumentError` naming
the layer, per UR-STG-10's acceptance criterion.

`isAbove` is the single place the containment ordering is interpreted. Putting
it here rather than in `workspace` is deliberate: the rule constrains edges the
store must reject no matter who writes them, including GeoJSON import and any
future external tool, so it lives with the data.

## 3.4 Vocabulary registry — `storage/vocabulary_registry.hpp`

```cpp
class VocabularyRegistry {
public:
    ~VocabularyRegistry();
    VocabularyRegistry(const VocabularyRegistry&) = delete;
    VocabularyRegistry& operator=(const VocabularyRegistry&) = delete;

    /// The standard vocabulary version this store was written against, which
    /// may be older or newer than the linked library's. Fixed at creation.
    int32_t recordedStandardVersion() const noexcept;

    /// Adds a workspace-local label. Legal at any time, including after
    /// stages have completed. Never requires a format migration.
    LabelId addLocal(const char* name);

    bool        find(const char* name, LabelId& out) const noexcept;
    const char* name(LabelId label) const;
    LabelOrigin origin(LabelId label) const;

    /// False for a label from a newer standard vocabulary than this library
    /// knows. Its identifier and string are still returned intact.
    bool isRecognised(LabelId label) const noexcept;

    int32_t count() const noexcept;
    LabelId at(int32_t index) const;

    ImportPolicy importPolicy() const noexcept;          // default Strict
    void         setImportPolicy(ImportPolicy policy);
};
```

**Thread-safety:** ThreadSafe; additions are serialised with every other
write. **Requirements:** UR-RES-17, UR-RES-18, UR-RES-19.

**Ids.** A store is created holding the ten standard labels, ids 1 to 10.
**Ids 1 to 65535 are reserved for the standard vocabulary, and workspace-local
labels number from 65536 upward**, so a later standard version can append ids
without colliding with a local id already written. `at` lists labels in
ascending id — standard, then local. The store's own table is authoritative for
`name()`: a label of a newer standard version keeps the identifier and string
it was written with.

**`isRecognised` is computed, not stored.** It is false for an id in 1..65535
above the reading library's `StandardVocabulary::labelCount()`, and true for
every other held label. A stored flag would be wrong the moment a newer library
opened the store, so the `labels` table has none (3.12).

Labels are stored as integer identifiers, never as strings on the object row —
UR-RES-17 requires the per-object cost of a label not scale with the length of
the label string, and its acceptance test doubles every label string and
asserts store size is substantially unchanged.

`isRecognised` returning `false` is not an error. A store written against a
newer vocabulary reports its unknown labels as unrecognised with identifier and
string intact, rather than dropping or renaming them (UR-RES-17).

The contents of the standard vocabulary are in `02-config.md` 2.2 — ten
labels in v1, resolving open question 8. This registry holds the *effective*
vocabulary of one store: those ten, plus whatever `addLocal` and import have
added to it.

**`find` matches case-insensitively, and that is load-bearing rather than
convenient.** The standard vocabulary is spelled in British English, as the
requirements are — `tumour` — while QuPath emits `Tumor`. UR-RES-8's acceptance
criterion is a QuPath round trip, so a case- and spelling-sensitive lookup
would send an ordinary exported file down the `Strict` rejection path for a
reason that has nothing to do with the user's data. Matching folds ASCII case
and then consults a fixed alias table shipped with the vocabulary —
`tumor`→`tumour`, `artifact`→`artefact`, `immune cells`→`immune`,
`ignore*`→`ignore`, where the `*` is an ordinary character, not a wildcard.
`name()` always returns the canonical spelling, so nothing downstream sees the
variant. A null or empty name is not found.

`addLocal` returns the existing id, adding no row and no event, when `find`
already resolves the name, aliases included. Otherwise it stores the name as
given with origin `WorkspaceLocal` and appends a `LabelAdded` event carrying
the label id, in the same transaction. A null or empty name throws
`InvalidArgumentError`. It does not touch any previously written object, which
is what lets a label added after the `nuclei` stage completed be applied by a
later stage with the existing nuclei unchanged (UR-RES-18).

The stored `ImportPolicy` governs GeoJSON import only (3.11). An import stage has
a policy of its own: the runner stores it here for the length of a GeoJSON import
and then restores the previous one, and a label-mask import neither reads nor
changes the stored one (`04-workspace.md` 4.4). It defaults to `Strict`,
persists in `meta`, and is read from the store on every call, so a change made
through another handle is seen. Both the policy in force and its outcome are
recoverable from the store, per UR-RES-19.

## 3.5 Object store and writer — `storage/object_store.hpp`

```cpp
class ObjectWriter;
using ObjectWriterPtr = std::shared_ptr<ObjectWriter>;

class ObjectWriter : public ObjectSink {
public:
    ~ObjectWriter() override;                  // flushes; logs and swallows
    ObjectWriter(const ObjectWriter&) = delete;
    ObjectWriter& operator=(const ObjectWriter&) = delete;

    /// Writes the record with this writer's `stage()` as its provenance. The
    /// record's own `stage()` is not read and cannot override it; the layer,
    /// geometry, label and measurements come from the record.
    void emit(const ObjectRecord& record) override;
    void flush() override;
    int64_t emittedCount() const override;

    int64_t batchSizeObjects() const noexcept;
    void    setBatchSizeObjects(int64_t size);

    /// The stage every object emitted through this writer is attributed to.
    StageId stage() const noexcept;
};

class ObjectStore : public ObjectSource {
public:
    ~ObjectStore() override;
    ObjectStore(const ObjectStore&) = delete;
    ObjectStore& operator=(const ObjectStore&) = delete;

    /// A writer that attributes everything it emits to `stage`. Any number may
    /// be held concurrently, from any threads; writes are serialised internally
    /// into batched transactions.
    ObjectWriterPtr writerForStage(StageId stage);

    CursorPtr query(const ObjectQuery& query) override;
    int64_t   count(const ObjectQuery& query) const override;
    bool      get(ObjectId id, ObjectRecord& out) const override;

    /// Removes every object a stage wrote. Used by re-run and by failure
    /// handling; appends StageDiscarded.
    void discardStage(StageId stage);

    int64_t totalObjectCount() const;
    int64_t objectCountInLayer(LayerId layer) const;

    /// The distinct measurement names the store holds, in ascending byte order
    /// (SQLite BINARY collation). Pointers live as long as the store.
    int32_t     measurementNameCount() const;
    const char* measurementNameAt(int32_t index) const;
};
```

**Thread-safety:** `ObjectStore` is ThreadSafe and a returned `CursorPtr` is
ThreadConfined. `ObjectWriter` is ThreadSafe for `emit`, `emittedCount`, the
batch-size pair and `stage`; `flush` requires exclusive access — the split
`EdgeWriter` and `AnnotationWriter` have (3.6, 3.7). Any number of writers may
be used concurrently; their commits are serialised.
**Requirements:** UR-RES-1, UR-RES-2, UR-RES-3, UR-EXE-7, UR-STG-5, UR-STG-6,
UR-OBS-2, UR-OBS-4, UR-QA-3, decisions 4, 5, 6, 8.

**The write path is the whole point of this class.** One `emit` call inserts
nothing by itself. Objects accumulate until `batchSizeObjects` is reached, then
one transaction inserts the object rows, the R\*Tree rows, and a single
`ObjectsAdded` journal row — together, or not at all:

```
BEGIN
  INSERT INTO objects      ... (batch)
  INSERT INTO object_rtree ... (batch)
  INSERT INTO measurements ... (batch)
  INSERT INTO events       ... (one row per distinct layer: layer, stage,
                                count, union bbox; ascending layer id)
COMMIT
```

Objects are inserted in arrival order; 3.12 measured per-batch sorting at 18%
slower. The batch size defaults to `Configuration::objectBatchSize()` and
`setBatchSizeObjects` (at least 1) takes effect at the next `emit`.
`emittedCount()` counts accepted records, pending and committed; a batch
dropped at commit no longer counts. The destructor flushes, logs a failure at
`Error`, and swallows it.

That atomicity is what makes the journal usable as a source of truth (UR-OBS-2):
a subscriber can never see an event for objects that are not yet queryable, and
objects can never appear unannounced. There is no separate publish step that a
crash can interrupt.

Writers do not need to be ordered, only serialised. Object identifiers come
from `ObjectRecord::id()`, which derives from the geometry's anchor — so a
worker computes its own identifiers and hands finished records to the writer
whenever it is ready. No reorder buffer, no scan-order frontier, no head-of-line
stalling, and identifiers identical across worker counts and tile sizes
(decision 8, UR-QA-3).

`emit` validates each record and throws `InvalidArgumentError`, adding
nothing, for: an undeclared or dropped layer, or the pixel layer; empty
geometry; an anchor outside the identifiable range (the message names the
anchor); a label the store does not hold; and an anchor already pending in the
same writer's batch for the same layer. `writerForStage` throws
`InvalidArgumentError` for an unknown stage and `IoError` on a `ReadOnly`
store.

**Objects within one layer may not overlap at their anchor, and `emit`
enforces it.** An anchor is the topmost-then-leftmost pixel of a shape
(decision 8), so two objects in one layer sharing that pixel derive the same
`ObjectId` — which is not a near-miss but a collision of the identity the
entire re-run, provenance and export story rests on. `emit` therefore throws
`InvalidArgumentError` naming both the layer and the anchor rather than
silently replacing, dropping or duplicating. A collision inside one writer's
pending batch is caught at `emit`. One with a committed row — from this
writer, another writer or another stage — is caught at commit by the
`UNIQUE(layer_id, anchor_id)` index: the whole batch is rolled back, its
pending objects are dropped, and the `emit` or `flush` that triggered the
commit throws. No partial batch is ever committed.

This is stated because nothing previously stated it and a benchmark found it:
a spike run placing ten million anchors at random produced an 0.81%
primary-key collision rate. That *rate* is an artifact — random placement
manufactures coincidences a real segmentation does not — but the invariant it
exposed is real, and no requirement forbids overlapping objects. A caller that
genuinely needs overlapping shapes puts them in separate layers, which costs a
declaration and preserves every identity guarantee.

**The writer owns the stage; the record owns everything else.** `stage` is the
one column a producer cannot supply: `emit` takes it from `stage()` and ignores
whatever the record holds, which is why `ObjectRecord` has no `setStage`
(`01-core.md` 1.6). Attribution is therefore a property of the handle a caller
was given rather than a value it fills in, and three guarantees rest on that
being unforgeable rather than merely conventional:

- `discardStage` and `discardEdgesOfStage` delete by stage. A record able to
  misattribute itself would let one stage's re-run delete another's objects, or
  survive its own (UR-STG-6).
- `StageVisibility::CompletedOnly` filters by the producing stage's status. A
  wrong stamp makes an in-flight object visible to a later stage, breaking
  UR-STG-5 by the query filter that is supposed to enforce it.
- The provenance UR-STG-4 records would answer "which stage produced this
  object" with whatever the producer asserted.

`GeoJsonImporter` (3.11) takes its `StageId` the same way and for the same
reason — imported objects are attributed to the import, not to whatever a file
claims.

An object read from the store and emitted again is attributed to the emitting
stage, not the original one. That is the required behaviour, not a caveat: the
new row is this stage's output and must be discarded with it.

**The read side is stamped through `ObjectRecord::restored`.** `core` exposes
no setter for the stage field (`01-core.md` 1.6); `Cursor::current()` and
`ObjectStore::get` deliver `ObjectRecord::restored(record, stage)`, a copy
whose `stage()` is the producing stage. That is not a setter in disguise:
`emit` ignores a record's stage, so a producer that calls `restored` with
another stage's id still writes under its own writer's stage, and the
two-sources-of-truth problem 1.6 closes stays closed.

`query` honours the `StageVisibility` of the query: `CompletedOnly` — the
default — admits objects whose stage status is `Complete`, stale or not, so a
later stage never sees another's partial output and UR-STG-5 holds by query
filter rather than by rollback. `IncludeInFlight` is the observer's opt-in
(UR-OBS-4). **`get` honours `CompletedOnly` too** — it is the default view, so
UR-STG-5 holds for point reads; an observer wanting an in-flight object uses
`query` with `IncludeInFlight`.

**Query semantics.** Results come in ascending `ObjectId` order — by layer,
then packed anchor — whatever the arrival order (UR-QA-3). A cursor holds one
read transaction for its lifetime, so it sees the snapshot taken by `query`:
objects committed later are not returned, and no batch is ever seen in part.
`Cursor::position()` is the zero-based index of the current record.

- A **rectangle** filter admits an object whose bounding box shares at least
  one pixel with the rectangle, edges half-open. The R\*Tree is SQLite's float
  `rtree`, which rounds outward, so it yields no false negatives even for
  coordinates beyond float precision; every candidate is then rechecked
  against the exact `int64` bounding box held in `objects`. With a polygon as
  well, the R\*Tree is searched once, for the boxes that meet both filters' boxes.
- A **polygon** filter tests the object's exact geometry in C++ on 64-bit
  integer coordinates. `Intersects` admits an object whose closed region meets
  the polygon's, touching included; `ContainedBy` admits one whose closed
  region lies inside or on the polygon's. Both are exact and implemented
  in-house — no clipping library, since a new third-party dependency in the
  viewer library would be a design change of its own. `AnchorInside` admits an
  object whose `geometry().anchor()` the polygon holds by
  `Polygon::contains`: the centre of the anchor pixel, even-odd, holes
  excluded, so an anchor on an edge shared by two regions belongs to exactly
  one of them. The R\*Tree and bounding-box prefilter is the same for all three
  predicates, since an admitted anchor lies in both boxes.
- **Filters over edges and annotations.** Each `EXISTS` clause over an assertion
  or edge table joins `stages sa ON sa.id = <table>.stage_id`, and under
  `CompletedOnly` adds `AND sa.status = Complete`; under `IncludeInFlight` the
  join is omitted, so an observer sees a running annotator's assertions and a
  default query does not (UR-STG-5, UR-OBS-4).
  - **`label(L)`** admits an object whose row label is `L` or that has a visible
    asserted label `L`.
  - **`LabelledOnly` / `UnlabelledOnly`** admit an object with a row label or at
    least one visible asserted label, and its negation.
  - **A measurement bound** is existential across the producing stage's
    `measurements` and the object's visible `measurement_assertions`, as
    `object_query.hpp` documents; an object with no measurement of that name
    fails the bound.
  - **`AttachedOnly` / `UnattachedOnly`** admit an object with a visible
    `parent_edges` row as child, and its negation. Attachment ignores the parent
    object's own visibility, since the edge is authoritative (3.6).
- Polygon filters and `limit` are applied in the cursor loop, after the exact
  checks, so `limit` counts records actually returned.

`measurementNameCount` and `measurementNameAt` list the names interned in
`measurement_names` (a name and its `.um`/`.um2` twin count separately),
ordered by `ORDER BY name` with SQLite's default BINARY collation, that is
memcmp of the UTF-8 bytes. Each call reads a snapshot, so a write between two
calls can shift indices. Returned pointers are interned in a set under a mutex,
as `StageStateReader`'s are, and stay valid for the store's life. `IoError` on a
closed store, `InvalidArgumentError` for an index out of range. `reporting` uses
them to expand `allMeasurements()`.

`totalObjectCount` and `objectCountInLayer` count every stored row, whatever
its stage's status; the latter is 0 for an unknown layer. `discardStage`
removes a stage's objects and everything *about* them, in one transaction: their
measurements and R*Tree rows, the label and measurement assertions on them by
any stage, and the parent edges and derived-from rows with either endpoint among
them, by any stage. It appends a `StageDiscarded` event carrying the number of
objects removed. The reason is in 3.7, "What each delete removes".

**A commit into a dropped layer fails.** An `ObjectWriter` holding pending
objects for a layer that `dropPrimitive` (3.3) has since dropped fails at its
commit with `InvalidArgumentError` naming the layer, drops the batch, and
nothing reappears; a later `emit` into the layer is refused the same way.

No method returns all objects at once. UR-RES-6 permits materialisation only as
an explicit, filter-bounded call, and it is provided by `reporting`.

## 3.6 Edge store — `storage/edge_store.hpp`

```cpp
class EdgeWriter;
using EdgeWriterPtr = std::shared_ptr<EdgeWriter>;

class EdgeWriter : public EdgeSink {
public:
    ~EdgeWriter() override;                    // flushes; logs and swallows
    EdgeWriter(const EdgeWriter&) = delete;
    EdgeWriter& operator=(const EdgeWriter&) = delete;

    /// Asserts that `child` is contained by `parent`. Both must lie in
    /// semantic layers, with the parent's layer a proper ancestor of the
    /// child's. Neither object is modified. Legal in either creation order.
    void assertParent(ObjectId child, ObjectId parent) override;

    /// Many-to-many, optional, valid when empty. One primitive may contribute
    /// to several objects and one object may be built from many primitives.
    void assertDerivedFrom(ObjectId derived, ObjectId primitive) override;

    void flush() override;
    int64_t assertedCount() const override;

    int64_t batchSizeEdges() const noexcept;
    void    setBatchSizeEdges(int64_t size);       // size < 1 throws

    /// The stage every edge asserted through this writer is attributed to.
    StageId stage() const noexcept;
};

class EdgeStore {
public:
    ~EdgeStore();
    EdgeStore(const EdgeStore&) = delete;
    EdgeStore& operator=(const EdgeStore&) = delete;

    /// A writer that attributes every edge it asserts to `stage`. Any number
    /// may be held concurrently, from any threads; writes are serialised
    /// internally into batched transactions.
    EdgeWriterPtr writerForStage(StageId stage);

    bool      parentOf(ObjectId child, ObjectId& out) const;
    CursorPtr childrenOf(ObjectId parent) const;
    bool      isAttached(ObjectId child) const;
    CursorPtr originsOf(ObjectId derived) const;
    CursorPtr derivedFrom(ObjectId primitive) const;

    /// Removes only the edges a stage asserted. Objects are untouched,
    /// including objects of other stages that this stage had attached.
    void discardEdgesOfStage(StageId stage);

    int64_t parentEdgeCount() const;
    int64_t derivedFromEdgeCount() const;
};
```

**Thread-safety:** `EdgeStore` is ThreadSafe; `EdgeWriter` is ThreadSafe for
`assertParent` and `assertDerivedFrom`, and `flush` requires exclusive access.
**Requirements:** UR-RES-5, UR-RES-14, UR-RES-16, UR-STG-4, UR-STG-6,
UR-OBS-2.

Edges are first-class records of the form *(child, parent, asserting stage)*,
never a property of the object. That is what lets a `nuclei` stage run before
any cell exists, writing unattached nuclei, and a later `cells` stage assert the
nucleus-to-cell edges without rewriting the nuclei (UR-RES-5).

**The writer owns the asserting stage**, exactly as `ObjectWriter` owns the
producing stage (3.5). An earlier draft put `assertParent` and
`assertDerivedFrom` on `EdgeStore` with a trailing `StageId assertingStage`
argument, which left the edge path with the forgeable attribution the object
path had already given up: `discardEdgesOfStage` deletes by that field, so a
caller passing another stage's id could delete edges belonging to a stage it
does not own, or leave its own behind for a re-run to duplicate (UR-STG-6).
Attribution is now a property of the handle in both stores, and there is no
overload that takes a stage.

`EdgeWriter` batches the way `ObjectWriter` does — edges accumulate until
`batchSizeEdges`, then one transaction inserts the edge rows and a single
`EdgesAsserted` journal row, together or not at all. The default comes from
`Configuration::objectBatchSize()`; edges are small and arrive at a comparable
rate, so a separate configuration key would be a knob nobody could reason
about. A caller who has a reason can still set it per writer.

**Ordering against the object writer matters, and did not before.** An edge's
endpoints must be committed before the edge is, or a crash between the two
batches leaves an edge pointing at nothing. `flush` therefore verifies both
endpoints exist and throws `InvalidArgumentError` naming the missing one, and a
stage emitting objects and edges in the same pass flushes its `ObjectWriter`
first — `StageRunner` does this (`04-workspace.md` 4.4). This is the one cost of
batching edges rather than writing them individually, and it is worth paying:
the reference object count implies an edge count of the same order, and a
transaction each would dominate the run.

`assertParent` throws `InvalidArgumentError` naming both layers when the parent
is in the same or a higher layer, or when either endpoint is in a primitive
layer — a primitive layer has no position in the hierarchy (UR-RES-14). The
parent need not be in the immediately adjacent layer: attaching a nucleus
directly to a tissue region succeeds when the `cells` layer is skipped.

**Containment is asserted, never derived.** The only checks are the layer-order
checks above: no component performs a point-in-polygon test to validate, infer,
or reject a parent edge, and none may be added. The hierarchy is what a stage
asserted, and the geometry is evidence for it rather than the definition of it.

This is not a shortcut, it is the only rule that survives multi-level analysis.
A `tissue` layer detected at level 4 has a boundary good to ±16 level-0 pixels
(3.3), while nuclei segmented at level 0 have boundaries good to one. Near the
margin the two disagree by construction, and a nucleus genuinely inside the
tissue can sit outside the mapped tissue polygon. Deriving containment
geometrically would make membership depend on which level each layer happened
to be analysed at — and would silently reclassify objects when a stage is
re-run at a different level, while their edges said otherwise.

A consumer is free to run its own point-in-polygon test and is warned that it
may legitimately disagree with the hierarchy; `coarsestAnalysisLevel` on both
layers is what tells it by how much. Where the two differ, **the edge is
authoritative** — for queries, for `childrenOf`, for export, and for every
count the library reports.

**A processing restriction is not an exception to this.** A stage restricted to
a layer is masked by that layer's geometry (`05-pipeline.md` 5.5), which is a
geometric test and looks at first like the thing this rule forbids. It is a
different question: the mask decides *what gets computed*, and leaves the
hierarchy to whatever the stage then asserts. An object the mask admitted has
no parent edge by virtue of having been admitted, and an object inside a
region it was never restricted to is not thereby outside anything. The rule
above governs edges; nothing governs edges but assertion.

An object with no parent edge is **unattached**, which is a valid state at any
layer, not an inconsistency, and `ObjectQuery::attachment(UnattachedOnly)`
queries for it.

`derivedFrom` is deliberately separate from parent edges and survives its
primitive layer being dropped: after the drop, the derived objects remain
complete and queryable and report no origins (UR-RES-16, UR-STG-12).

Layer validation happens at `assertParent`, not at `flush`, so a
hierarchy violation is reported at the call that made it rather than hundreds
of edges later. Endpoint existence is the opposite case and is necessarily
deferred: the object it names may still be sitting in an unflushed object
batch, so checking it eagerly would reject edges that are perfectly valid by
the time they commit.

**One parent per child, store-wide.** `parent_edges` is keyed by the child, so a
child has at most one parent, whatever the stage. Re-asserting the identical
edge from the same stage is a no-op. Any other assertion on an attached child,
another parent or the same parent from another stage, is a conflict:
`InvalidArgumentError` naming the child, the existing parent and its stage, at
the call when the edge is pending in the same writer and otherwise at flush.

**`assertParent` validation.** It throws `InvalidArgumentError` at the call when
either id is invalid, when either layer is unknown or primitive (the message
names both layers), or when the parent's layer is not an ancestor of the
child's, that is when `!layers.isAbove(childLayer, parentLayer)`, which covers a
same-layer, higher or other-branch parent. `assertDerivedFrom` throws at the
call when either id is invalid, `derived` is not in a semantic layer, `primitive`
is not in a primitive layer (naming both layers) or the primitive's layer is
dropped. Either call also refuses an endpoint in the pixel layer, naming both
layers: that layer holds no objects, so the edge could only fail the whole batch
at flush.

**The flush endpoint check.** Inside the batch transaction each endpoint is
resolved through the `UNIQUE(layer_id, anchor_id)` index, whatever its stage's
status. A missing endpoint throws `InvalidArgumentError` with the message
`EdgeWriter::flush: <role> <layer name>/<anchor> does not exist`, where role is
`child`, `parent`, `derived` or `primitive`. The whole batch rolls back and its
pending edges are dropped. `assertedCount()` counts accepted calls, pending and
committed. `setBatchSizeEdges(n)` throws for `n < 1`, and the default is
`Configuration::objectBatchSize()`. `writerForStage` throws
`InvalidArgumentError` for an unknown stage and `IoError` on a `ReadOnly` store.

**Tables.** `parent_edges(child_rowid INTEGER PRIMARY KEY, parent_rowid NOT
NULL, stage_id NOT NULL) WITHOUT ROWID`, with an index on `parent_rowid`.
`derived_from(derived_layer, derived_anchor, primitive_layer, primitive_anchor,
stage_id, PRIMARY KEY(all five)) WITHOUT ROWID`, with an index on
`(primitive_layer, primitive_anchor)`. `derived_from` is keyed by `ObjectId`, not
by rowid, because its rows outlive a dropped primitive (3.3) and `objects.rowid`
(no `AUTOINCREMENT`) may be reused. Two stages asserting the same pair make two
rows, and reads are `DISTINCT`. No B table has a stage index: the 3.7
measurements were taken without one, and a discard scans the table once per
re-run.

**Reads and visibility.** Reads use the default view, `CompletedOnly`: an edge is
visible when its asserting stage is `Complete`, stale or not. `parentOf` and
`isAttached` look at the edge alone, since the edge is authoritative, so the
parent object's own visibility is not consulted; an unknown child is
unattached. `childrenOf`, `originsOf` and `derivedFrom` return the records that
are visible under `CompletedOnly` and joined through a visible edge, in
ascending `ObjectId`, each stamped by `ObjectRecord::restored`. `originsOf`
inner-joins `objects`, so dropped primitives yield nothing, and `derivedFrom(p)`
is empty once `p` no longer exists. `parentEdgeCount` and `derivedFromEdgeCount`
count every stored row, whatever its visibility. `discardEdgesOfStage` deletes
both tables' rows for that stage and throws `InvalidArgumentError` for an
unknown stage.

**Events.** One `EdgesAsserted` event per committed batch, appended only when
the batch inserted at least one new row: the writer's stage, the number of new
parent-edge and derived-from rows as the count, the union of the child and
derived objects' boxes, and their layer when all share one, otherwise invalid.
`discardEdgesOfStage` appends `StageDiscarded(stage, count 0)`, which is
truthful, since it removes no objects, and lets an observer learn of the
retraction (UR-OBS-4).

## 3.7 Annotation store — `storage/annotation_store.hpp`

```cpp
class AnnotationWriter;
using AnnotationWriterPtr = std::shared_ptr<AnnotationWriter>;

class AnnotationWriter : public AnnotationSink {
public:
    ~AnnotationWriter() override;              // flushes; logs and swallows
    AnnotationWriter(const AnnotationWriter&) = delete;
    AnnotationWriter& operator=(const AnnotationWriter&) = delete;

    /// Attaches `label` to an object that already exists, attributed to this
    /// writer's `stage()`. The object row is not touched: the label it
    /// carries, if any, remains the producing stage's own assertion
    /// (`01-core.md` 1.6). Idempotent — the same stage asserting the same
    /// label on the same object twice is one row, not two.
    void assertLabel(ObjectId object, LabelId label) override;

    /// Attaches a named measurement, attributed to this writer's `stage()`.
    /// Idempotent for an identical value; asserting the same name twice with
    /// different values throws `InvalidArgumentError` rather than letting
    /// arrival order decide (UR-QA-3).
    void assertMeasurement(ObjectId object, const char* name, double value,
                           MeasurementUnit unit) override;

    void flush() override;
    int64_t assertedCount() const override;

    int64_t batchSizeAnnotations() const noexcept;
    void    setBatchSizeAnnotations(int64_t size);   // size < 1 throws

    /// The stage every annotation asserted through this writer is attributed to.
    StageId stage() const noexcept;
};

class AnnotationStore {
public:
    ~AnnotationStore();
    AnnotationStore(const AnnotationStore&) = delete;
    AnnotationStore& operator=(const AnnotationStore&) = delete;

    /// A writer that attributes every annotation it asserts to `stage`. Any
    /// number may be held concurrently, from any threads; writes are
    /// serialised internally into batched transactions.
    AnnotationWriterPtr writerForStage(StageId stage);

    /// The object's **effective label set**: the producing stage's label from
    /// the object row first, when it has one, then every asserted label in
    /// ascending `LabelId` order. The order is fixed rather than insertion
    /// order because annotations arrive from workers in no particular
    /// sequence and exports must be byte-identical across runs (UR-QA-3).
    int32_t labelCount(ObjectId object) const;
    LabelId labelAt(ObjectId object, int32_t index) const;

    /// Who asserted the label at `index` — the producing stage for the row
    /// label, the annotating stage for the rest (the smallest stage id among
    /// those that asserted that label).
    StageId labelAssertedBy(ObjectId object, int32_t index) const;

    /// Measurements asserted by stages other than the producer. The
    /// producer's own stay on the record (`01-core.md` 1.6); these are the
    /// additions, ordered by name and then by stage id. The returned
    /// `Measurement`'s name is interned by the store and valid until the
    /// `Store` is destroyed.
    int32_t     assertedMeasurementCount(ObjectId object) const;
    Measurement assertedMeasurementAt(ObjectId object, int32_t index) const;
    StageId     measurementAssertedBy(ObjectId object, int32_t index) const;

    /// Resolves the one thing the effective sets leave ambiguous: two stages
    /// asserting the same measurement name on one object. False when that
    /// stage asserted no measurement of that name.
    bool assertedMeasurement(ObjectId object, const char* name, StageId stage,
                             Measurement& out) const;

    /// Removes only the annotations a stage asserted. Objects are untouched,
    /// including the objects of other stages that this stage had annotated.
    void discardAnnotationsOfStage(StageId stage);

    int64_t labelAnnotationCount() const;
    int64_t measurementAnnotationCount() const;

    /// The distinct (asserting stage, name) pairs among the measurement
    /// assertions, whatever their visibility, ordered by stage id, then name
    /// bytewise. The name is interned for the store's life. Reporting builds
    /// its stage-qualified columns from it (`07-reporting.md` 7.2).
    int32_t assertedMeasurementColumnCount() const;
    void    assertedMeasurementColumnAt(int32_t index, StageId& stage,
                                        const char*& name) const;

    /// A raster source over `layer` whose Label content carries the effective
    /// label. Takes `core::makeLayerRasterSource`'s parameters minus the
    /// `ObjectSource&`, because the store is the source.
    TileRasterSourcePtr layerRasterSource(LayerId layer,
                                          LayerRasterContent content) const;
};
```

**Thread-safety:** `AnnotationStore` is ThreadSafe; `AnnotationWriter` is
ThreadSafe for `assertLabel` and `assertMeasurement`, and `flush` requires
exclusive access — exactly `EdgeWriter`'s split, for exactly its reason.
**Requirements:** UR-RES-4, UR-RES-17, UR-RES-18, UR-STG-4, UR-STG-6, UR-QA-3,
UR-STG-5, UR-EXT-4.

**An annotation is an assertion about an object, not a part of it.** This is
the same move 3.6 makes for containment, applied to classification: a record of
the form *(object, asserting stage, claim)*, stored separately, deleted by the
stage that made it. It exists because the design had no way to express the
commonest workflow in the domain — detect cells in one stage, decide what they
are in another. An object row has one `stage` column, which conflates *who
found this shape* with *who said something about it*; as long as a label lived
on that row, the second stage had nowhere to put its answer.

**The writer owns the asserting stage**, as `ObjectWriter` and `EdgeWriter` do
(3.5, 3.6). There is no overload taking a `StageId`, and for the same reason:
`discardAnnotationsOfStage` deletes by that field, so a forgeable attribution
would let one stage delete another's work or leave its own behind for a re-run
to duplicate (UR-STG-6).

**The object row keeps its label, and that is not a half-measure.** A stage
that detects and classifies in one pass — most of them — should not write two
rows to say one thing, and the label it sets is already correctly attributed,
because the producing stage *is* the asserting stage. The row label is
therefore an annotation stored inline for the case where the two stages
coincide. Nothing competes: the effective label set is the row label, when
present, together with the asserted ones, and no precedence rule is needed
because none of them overrides another. What changed is the cardinality a
*consumer* sees — `hasLabel()` on a record still answers for the producer
alone, and the effective set is what queries and exports use.

**The effective set reaches raster sources through the store.** `core`'s
`makeLayerRasterSource` with `LayerRasterContent::Label` writes each record's
own row label, because an `ObjectSource` delivers `ObjectRecord`s and the
effective set is not reachable through that interface (`01-core.md` 1.9), so a
label asserted by annotation would never appear in a label raster built from a
store. `AnnotationStore::layerRasterSource(layer, content)` closes that gap. It
lives on `AnnotationStore` because the source reads annotations, it takes every
content, so a caller cannot reach `core`'s row-label-only `Label` by mistake, and
it needs no change to `core`.

- **Membership and ObjectAnchor** return `core::makeLayerRasterSource(
  store.objects(), layer, content)` unchanged.
- **Label** wraps `core`'s own source rather than copying its grid arithmetic. A
  storage-private `ObjectSource` serves the objects of the layer visible under
  `CompletedOnly` and replaces each record's row label by the **effective
  label**, the first member of the effective set: `COALESCE(o.label_id,
  (SELECT MIN(a.label_id) FROM label_assertions a JOIN stages s ON s.id =
  a.stage_id WHERE a.object_rowid = o.rowid AND s.status = Complete))`, or no
  label when both are null (rasterised as 0). `core`'s source then does the
  padded tile query and the rasterisation, so where objects overlap the smallest
  `ObjectId` wins, and the choice among an object's several labels is fixed
  (ascending `LabelId`), so the raster is identical across runs (UR-QA-3). Each
  `fillTile` runs one read transaction. The cost, one extra annotation lookup per
  row, is the price of keeping the grid code in one place.
- **Type and lifetime.** `planeType()` is `Int32` and `planeCount()` is 1. The
  store is borrowed (C-8) and the Label source reaches it through the store's
  gate, so `fillTile` after `close()` throws `IoError` `store is closed`. A
  dropped layer yields background.
- **Throws** `InvalidArgumentError` for an unknown layer, the pixel layer or an
  out-of-range content.

**Three deletes, and they are deliberately not symmetric.** `discardStage`
(3.5) removes a stage's objects and everything *about* them, in one transaction:
their measurements and R\*Tree rows, the label and measurement assertions on
them by any stage, and the parent edges and derived-from rows with either
endpoint among them, by any stage. It does not remove the stage's own assertions
about other stages' objects; that is `discardEdgesOfStage` (3.6) and
`discardAnnotationsOfStage`, which delete rows only, leave every object in
place, and append `StageDiscarded(stage, count 0)`. `StageRunner`
(`04-workspace.md` 4.4) calls whichever it needs. Derived-from rows go with a
discard but are kept by a drop (3.3) because a discarded stage's layer can be
repopulated, and a kept row would re-attach to new geometry with a coincident
anchor, while a dropped layer never can. A re-run of an annotating
stage takes `discardAnnotationsOfStage` and disturbs nothing it did not write.
A re-run of a *producing* stage takes `discardStage`, which destroys the annotations downstream
stages had attached — and that is correct rather than a loss, because those
stages read the layer and are therefore already stale by the `LayerRead` path
(`04-workspace.md` 4.5), so each must re-run and re-assert. The alternative —
orphaned annotations waiting for identical geometry to reappear — would make a
stale annotation indistinguishable from a current one.

**Validation mirrors `emit`.** `assertLabel` throws `InvalidArgumentError` at
the call for an invalid id or a label the store does not hold. `assertMeasurement`
throws at the call for an invalid id, a null or empty name, a non-finite value or
a unit out of range. Object existence is checked at flush, as for edges (3.6): the
object is resolved through `UNIQUE(layer_id, anchor_id)` inside the batch
transaction, and a missing one fails the batch, which rolls back and drops its
pending rows, with an `InvalidArgumentError` naming the object. A stage may only
annotate layers it declared with `annotatesLayer` (`04-workspace.md` 4.2), checked by
`StageRunner` before the run so the failure arrives before the work does — the
same two-place treatment `writesLayer` already gets. An object stage's rule asserts through
its stage's writer too, on the objects of the layer it selects (`04-workspace.md` 4.4).

**Visibility follows the asserting stage, not the object's.** An annotation
becomes queryable under the rules of 3.5: `StageVisibility::CompletedOnly` by
default, so a later stage never sees a running annotator's partial output
(UR-STG-5), and an observer opts in and accepts retraction (UR-OBS-4). A stage
that is complete but *stale* keeps its annotations visible, because stale is
not discarded — the flag says the answer may be out of date, and
`StageStateReader::isStale` (3.10) is how a consumer finds that out, exactly as
for objects.

Batched and journalled like everything else here: one transaction inserts the
annotation rows and a single `ObjectsAnnotated` event, so UR-OBS-2's guarantee
that no event outruns its data holds for this path too.

One event per committed batch, appended only when the batch inserted at least
one new row: `ObjectsAnnotated` with the writer's stage, the number of distinct
objects that gained at least one new row as the count, the union of their boxes,
their layer when all share one (otherwise invalid) and an invalid label.

**Idempotency and conflicts.** An identical label, or an identical `(name,
value, unit)` compared with `==`, is one row. A different value or unit for the
same `(object, stage, name)` throws `InvalidArgumentError` naming the object and
the name: at the call when both are pending in one writer, otherwise at flush.
`assertedCount()` counts accepted calls. The batch default is
`Configuration::objectBatchSize()`, and `setBatchSizeAnnotations(n)` throws for
`n < 1`. Names are interned through the same `measurement_names` table as
`measurements`, and `assertedMeasurementAt` returns a `Measurement` built by
`Measurement::restored` (`01-core.md` 1.5), whose name the store interns and
keeps valid until the `Store` is destroyed.

**Reads and visibility.** The default view is `CompletedOnly`: an asserted label
or measurement is visible when its asserting stage is `Complete`, stale or not,
and the row label is part of the set when the object is visible. An object that
is missing or not visible has `labelCount` and `assertedMeasurementCount` equal
to 0 and `assertedMeasurement` returns false. The effective set is ordered row
label first, then asserted labels ascending by `LabelId`, deduplicated across
stages, and `labelAssertedBy` names the smallest stage id among the stages that
asserted that label. Asserted measurements are ordered by name, then by stage
id. An indexed accessor with an out-of-range index throws
`InvalidArgumentError`, and each call is its own snapshot.
`assertedMeasurementColumnCount/At` (reporting plan B, decision 9) ignore
visibility: they list every stored `(stage_id, name)` pair, so a report's
columns do not change with stage status; a stage's discard removes its pairs.
Their errors are `ObjectStore::measurementNameAt`'s. `assertedMeasurementColumnCount()`
reads every pair in one scan of `measurement_assertions` and keeps them as the
store's snapshot (under a mutex); `assertedMeasurementColumnAt()` indexes the
snapshot the most recent count took, reading no table, so callers call the count
first. A column resolution, and so one export, costs one scan of the assertions
table.

**Both annotation tables are `WITHOUT ROWID`, keyed by their natural key, and
measurement names are interned.** `label_assertions` is keyed
`(object_rowid, stage_id, label_id)`; `measurement_assertions` is keyed
`(object_rowid, stage_id, name_id)`, where `name_id` references a
`measurement_names` table instead of the name being repeated on every row.

**That is the opposite of what 3.12 concludes for `objects`, and the inversion
is the point.** An object row carries a geometry blob of a couple of hundred
bytes, so a unique index duplicates only the key and the gain on insert order
dominates. An annotation row is three integers, so a unique index duplicates
very nearly the whole row and you maintain two B-trees to hold it. Measured at
ten million assertions (2026-10-10):

| `label_assertions` scheme | Ascending | Shuffled | Store |
|---|---|---|---|
| **`WITHOUT ROWID`, natural key** | **56.4 s** | **23.1 min** | **+137 MB** (13.8 B/row) |
| rowid key + unique index | 61.8 s | 29.0 min | +352 MB (35.5 B/row) |

The clustered form wins on both orders and is **2.6× smaller**. Taking 3.12's
rule as a general one would have cost 215 MB per slide and time on every pass.

**Interning measurement names halves the store.** Thirty million measurement
assertions — three per object — cost **1,586 MB** with the name as TEXT on
every row against **778 MB** interned, a saving of **808 MB per slide**, with
both figures reproducing byte for byte across four runs. Where the timing was
reproducible the interned form was also about **twice as fast**, the same
factor as the size and the expected one for a pass whose cost is bytes written.
This is UR-RES-17's reasoning, which 3.4 applies to labels and which nothing
had yet applied to measurement names. **It applies equally to `measurements`**,
the producing stage's own table, which stores names the same way; the
assertion table was measured because it is the one with a ten-million-row pass
behind it.

**Write order dominates every schema choice here by an order of magnitude.**
The same ten million label assertions cost 56 seconds written in ascending
object order and 23 minutes written in random order — **24.6×**, the largest
single factor measured anywhere in this design. UR-EXE-8's budget survives the
first comfortably and fails on the second, so delivering annotations in object
order is a correctness-of-schedule property of an annotating stage rather than
a tuning option. `04-workspace.md` 4.4 does not state it, and should.

> The realistic order is neither bound, and it behaves like the good one.
> Workers complete tiles out of sequence, but a tile's objects are contiguous
> in `object_id`, so the store sees a few thousand ascending runs rather than
> ten million random probes. Measured: 7,745 runs of about 1,282 objects took
> **36.6 seconds**, indistinguishable from the ascending figure once drive
> variance is allowed for. The 24.6× penalty requires genuinely random arrival,
> which no tile-sweeping stage produces.

> **The constraint is stated because nothing enforces it, not because the
> current schedule violates it.** A stage that annotates by walking a spatial
> query, or one that reorders work across tiles, lands in the shuffled case and
> loses the budget. Per-batch sorting is not a remedy: 3.12 measured it
> worthless for the objects table, and nothing here suggests it would do
> better.

## 3.8 Raster store — `storage/raster_store.hpp`

```cpp
enum class RasterCompression : int32_t { None, Lzw, Deflate };

/// Declared before anything runs, like a layer (UR-STG-10): the dependency
/// graph must resolve before the first stage starts, and a reader declared
/// ahead of its writer must have something to name. The constructor and the
/// setters never validate; `RasterRegistry::declare` does.
class RasterDeclaration {
public:
    RasterDeclaration(const char* name, DataType, int32_t planeCount);
    RasterDeclaration(const RasterDeclaration&);
    RasterDeclaration(RasterDeclaration&&) noexcept;
    RasterDeclaration& operator=(const RasterDeclaration&);
    RasterDeclaration& operator=(RasterDeclaration&&) noexcept;
    ~RasterDeclaration();

    RasterDeclaration& compression(RasterCompression);   // default Deflate
    RasterDeclaration& description(const char*);

    // Read-only getters. Their names avoid the fluent setters', which
    // already take `compression` and `description`.
    const char*       name() const noexcept;
    DataType          planeType() const noexcept;
    int32_t           planeCount() const noexcept;
    RasterCompression compressionValue() const noexcept;
    const char*       descriptionText() const noexcept;     // never null
};

class RasterWriter;
using RasterWriterPtr = std::shared_ptr<RasterWriter>;

class RasterWriter : public RasterSink {
public:
    /// Abandons any tiles not yet flushed; never publishes.
    ~RasterWriter() override;

    /// Accumulates one tile at the run's analysis level. Tiles may arrive in
    /// any order and need not cover the raster; unwritten area reads as zero.
    void writeTile(const BlockView&) override;

    /// Completes the raster: builds the pyramid down from the written level
    /// and publishes it. Until this returns, the raster is not readable and
    /// `RasterRegistry::isPopulated` is false. Terminal: a second call is a
    /// no-op. With no tile written it publishes nothing and appends no event.
    void flush() override;
    int64_t tilesWritten() const override;

    RasterId raster() const noexcept;
    StageId  stage() const noexcept;
};

class RasterRegistry {
public:
    RasterId declare(const RasterDeclaration&);

    bool        find(const char* name, RasterId& out) const noexcept;
    const char* name(RasterId) const;
    DataType    planeType(RasterId) const;
    int32_t     planeCount(RasterId) const;
    bool        exists(RasterId) const noexcept;

    /// False until some stage has written and flushed it, and its file is
    /// present. A raster that was declared and never written is legal and
    /// reads as zero.
    bool    isPopulated(RasterId) const noexcept;
    StageId writerStage(RasterId) const;
    int32_t writtenAtLevel(RasterId) const;
    double  writtenScale(RasterId) const;       // level-0 pixels per raster pixel, along x
    int64_t bytesOnDisk(RasterId) const;

    /// A writer that attributes the raster to `stage`. One at a time per
    /// raster: unlike objects, a raster has a single producing stage, because
    /// two stages writing overlapping tiles of one image have no merge rule.
    RasterWriterPtr writerForStage(StageId, RasterId);

    /// Reads a populated raster one tile at a time, at whatever level and
    /// region the view carries — the same interface a layer rasterises
    /// through (`01-core.md` 1.9), so a consumer cannot tell whether the
    /// coarse product it reads was pixels or objects.
    TileRasterSourcePtr sourceFor(RasterId) const;

    /// Removes the rasters a stage wrote: deletes their files and clears the
    /// population state. The declarations survive, as a layer's does.
    void discardRasterOfStage(StageId);

    int32_t count() const noexcept;
    RasterId at(int32_t index) const;
    int64_t  totalBytesOnDisk() const;

    /// The directory that holds the raster files: the store path with
    /// "-rasters" appended, as UTF-8. Valid while the store lives.
    const char* directory() const noexcept;

    /// Deletes the files in `directory()` that no raster refers to and no live
    /// writer of this store owns; returns the bytes reclaimed.
    int64_t removeUnreferencedFiles();
};
```

**Thread-safety:** `RasterRegistry` is ThreadSafe; `RasterWriter` is
ThreadSafe for `writeTile`, and `flush` requires exclusive access.
**Requirements:** UR-RES-7, UR-STG-4, UR-STG-6, UR-STG-9, UR-STG-10.

**A raster is not a layer, and `RasterId` is not a `LayerId`.** Twenty-five
functions in this specification take a `LayerId`, and about half of them —
`parent`, `depth`, `childCount`, `isAbove`, `objectCountInLayer`,
`ObjectId::fromAnchor`, `ObjectQuery::layer`, `restrictToLayer`,
`annotatesLayer` — mean nothing for an image. Admitting rasters under the same
type would give every one of them a runtime precondition that the type system
does not express and a caller discovers by hitting it: `ObjectQuery().layer(
probabilityMap)` would return an empty cursor rather than refuse. A `LayerId`
therefore keeps its single meaning — it names a collection of objects — and
rasters get their own identifier and their own registry. The cost is a
parallel registry of about a dozen functions; the alternative was a dozen
preconditions.

**The pixels live beside the store, not in it.** A level-0 `Float32`
probability map for the reference slide is 8×10⁹ pixels, 32 GB, which belongs
in neither a SQLite file nor a backup of one. Each raster is a pyramidal TIFF
in a subdirectory of the workspace — *not* the scratch subdirectory, which
`Workspace::create` and `open` clear (`04-workspace.md` 4.1) — and the store
holds one row naming it.

**The module reads and writes those files with libtiff directly.** libtiff is
linked privately into `slideio-processor-data` and never exported; on Linux its
symbols are hidden like SQLite's, so it cannot interpose on SlideIO's copy. The
module never links SlideIO and never links OpenCV. The installed SlideIO
libraries embed OpenCV statically, so linking them would put OpenCV into the
viewer's data library, against design 5.1; that is the reason the raster code is
not built on SlideIO. The files are nevertheless standard tiled pyramidal
BigTIFFs (below), so SlideIO and any GDAL-based reader is expected to open them (untested, S54). The two
libtiff copies, ours and SlideIO's, are both static and private, so their
versions need not match. The alternative placement was `reporting`, but
persistence with stage attribution, lifecycle and discard is this module's
subject, while `reporting` exports finished results to consumers.

**Build (S40).** Conan `libtiff/4.7.1`, with `zlib` on and `jpeg`, `jbig`,
`lzma`, `zstd`, `webp`, `libdeflate` and `cxx` off; the recipe has no `lerc`
option, so LERC is always off. It is linked `PRIVATE` as `TIFF::TIFF`, beside
`ZLIB::ZLIB`, and `zlib/1.3.2` is a direct requirement because the writer's spool
uses zlib itself. A guard in `src/CMakeLists.txt` fails the configure if
`slideio-processor-config`, `-storage` or `-data` lists a `slideio::` target or
OpenCV among its link libraries. Every
handle is opened through `TIFFClientOpenExt` over the module's own `std::FILE*`,
with the path taken through `std::filesystem::u8path` so non-ASCII paths work on
every platform, and with its own error and warning handlers. A libtiff failure
therefore becomes an `IoError` naming the operation and the file, with libtiff's
text as the cause, and no handle shares mutable state with another.

**File layout (S41).** BigTIFF always: one layout is simpler than switching at
4 GB, and every target reader handles it. Tiled, 512×512. A multi-page
reduced-resolution pyramid, not SubIFDs: page 0 is full resolution, and page
*k* has `NewSubfileType = FILETYPE_REDUCEDIMAGE` and half the size of page
*k−1*, rounded up. This is GDAL's and COG's internal-overview layout.
`PLANARCONFIG_SEPARATE`, one TIFF sample per plane, matching `BlockView`'s planar
layout. `PHOTOMETRIC_MINISBLACK`; `SamplesPerPixel = planeCount`; `ExtraSamples`
is `planeCount − 1` × `EXTRASAMPLE_UNSPECIFIED`. `BitsPerSample` and
`SampleFormat` follow `DataType`: `UINT` for Byte, UInt16, UInt32 and UInt64;
`INT` for Int8, Int16, Int32 and Int64; `IEEEFP` for Float16, Float32 and
Float64. **Every tile of every page is written:** a tile no call touched is
zeros, encoded once per page and reused, so no reader meets a sparse tile. Page
0's `ImageDescription` is one JSON object: `{"slideioProcessorRaster":1,"name":…,
"description":…,"dataType":"<dataTypeName>","level":L,"scaleX":sx,"scaleY":sy}`.

**Compression (S42).** `None` is `COMPRESSION_NONE` with no predictor. `Lzw` is
`COMPRESSION_LZW` and `Deflate` is `COMPRESSION_ADOBE_DEFLATE` at zlib level 6;
both take a predictor, `PREDICTOR_HORIZONTAL` for every integer type and
`PREDICTOR_FLOATINGPOINT` for Float32 and Float64, and none for Float16, whose
floating predictor GDAL does not read reliably.

**Pyramid (S43).** Pages are added until both dimensions are at most 512, each
built from the one above it by 2×2 blocks to 1; edge blocks have 1 or 2 samples
present. **Integer types take the top-left sample present** (nearest), so label,
anchor and class values are never invented, and an `Int64` anchor survives
exactly. **Float types take the mean of the samples present that are not NaN,
NaN only when every sample present is NaN** (NaN means no data), computed in
`double` and rounded once to the sample type: a Float16 sample is read through
`float`, which holds every half exactly, and its mean is rounded from `double`
straight to half, ties to even, never through `float`, which could round it
twice. The rule is decided by sample type alone, because the declaration
carries no semantics: a continuous Byte map gets nearest too, which loses
smoothness and never correctness.

**Opt-in OME-TIFF layout (reporting plan C, decision 1).** The writer,
`detail::writePyramidTiff`, takes a `PyramidLayout`. `Sequential`, the
default, is the layout above; `RasterRegistry` always uses it, so store format
v2 is unchanged, and a golden test pins its bytes. `OmeSubIfds` is for exported
rasters (`RasterTiffWriter`, `MaskWriter`, SDS 07 §7.6), which SlideIO's
`OMETIFF` driver must open with every level. Compression, predictor, planes,
sample format and downsampling are those of S41–S43; what differs:

- Page 0, full resolution, is the only top-level IFD. Pages 1.. are its
  SubIFDs (`TIFFTAG_SUBIFD`, filled by libtiff as each is written), each
  `FILETYPE_REDUCEDIMAGE`.
- Every page is tiled, including a page that fits in one tile (both sides at
  most 512, which is only ever the last). This needs a SlideIO whose OME-TIFF
  driver crops a one-tile level's 512×512 TIFF tile to the level
  (`OTScene::readTile`, Booritas/slideio PR #102). Older SlideIO stretches that
  tile onto the level, so the coarsest level of every pyramid, and the only
  level of a raster of at most 512×512, reads wrong there; the layout used to
  write such a page striped to avoid it. The masks tests read both cases back
  through SlideIO.
- Page 0's `ImageDescription` is minimal OME-XML (schema 2016-06) instead of
  the S41 JSON: one `Image ID="Image:0"` whose `Name` is the caller's name
  (markup escaped, tab, line feed and carriage return as character
  references, other control characters dropped; possibly empty), with one
  `Pixels ID="Pixels:0"` carrying
  `DimensionOrder="XYCZT"`, `Type`, `SizeX`, `SizeY`, `SizeC` = plane count,
  `SizeZ="1"`, `SizeT="1"` and `Interleaved="false"`, and, when the caller
  gives a pixel size above 0, `PhysicalSizeX`/`PhysicalSizeY` in µm with
  `PhysicalSizeXUnit`/`PhysicalSizeYUnit="µm"`; and inside it one
  `<TiffData IFD="0" PlaneCount="1"/>`, preceded, when there is more than one
  plane, by `<Channel ID="Channel:0:0" SamplesPerPixel="N"/>` for N planes: the
  planes are the samples of one IFD, which Bio-Formats expects a `Channel` to
  say; SlideIO counts channels by `SizeC` and only records the `Channel`'s
  attributes (`otscene.cpp`, `initializeChannelAttributes`). `Type` is `uint8`, `int8`, `uint16`,
  `int16`, `int32`, `float` or `double`, for Byte, Int8, UInt16, Int16,
  Int32, Float32 and Float64. Every other type is refused
  (`UnsupportedDataTypeError`, naming those seven) before the file is
  created: OME-XML has no half-float type, and SlideIO's directory scan
  (`retrieveTiffDataType`, `imagetools/tifftools.cpp`) reads a 32-bit sample
  only as `SAMPLEFORMAT_INT` or `IEEEFP` and a 64-bit one only as `IEEEFP`, so
  a UInt32, UInt64 or Int64 file would open with no scene. Label masks are
  Int32.
- No path, file name, UUID or other identifier is written: the OME-XML names
  nothing outside the file.

What SlideIO's driver requires (`extern/slideio/src/slideio/drivers/ome-tiff`):
an `Image` with an `ID` (`otslide.cpp`, `createSlide`); `Pixels` with
`DimensionOrder`, `Type`, and `SizeC`, `SizeZ`, `SizeT`, `SizeX`, `SizeY` all
above 0 (`otscene.cpp`, `initialize`); at least one valid `TiffData`
(`otscene.cpp`, `extractTiffData`; `IFD` and `PlaneCount` default to 0 and 1,
and without a `UUID` the file itself is read, with a logged warning,
`tiffdata.cpp`); both units for a physical size to count (`otscene.cpp`,
`initialize`); and the reduced levels as SubIFDs of the first directory
(`otscene.cpp`, `extractImagePyramids`; `tifftools.cpp`, `scanTiffDir`).
`Interleaved` and the `Pixels` `ID` are not read by SlideIO; they are written
for the schema and other OME readers.

**Location and names (S44).** The directory is `<store path>-rasters/`, the store
path with `-rasters` appended, as with `-wal`, `-shm` and `-writer.lock`; two
stores in one directory therefore never share one, and it sits inside the
workspace directory, so UR-STG-9's directory unit holds. It is created by the
first `writerForStage`, never by `declare`. File names are 32 random hex digits,
with `.tif` for a raster and `.spool` for its spool. The row stores the **file
name only**, never a path, so a moved or copied workspace still resolves.

**Level and geometry of written tiles (S45, as amended).** The first accepted
tile fixes the raster's **level** only: `writtenAtLevel = view.level()`, and
every later tile must have the same `level()`. The **scale** is not fixed by the
first tile. It is read from the views' integers, as SDS 01 §1.17 requires:
`scaleX = slideRect().width / width()` of the **widest** written view, and
`scaleY = slideRect().height / height()` of the **tallest**. It is provisional
while tiles arrive and final at `flush`. Each tile's extent must agree with that
scale to within one level pixel (`|slideRect().width − width·scaleX| ≤ scaleX`,
and likewise for y), which a clipped edge tile satisfies. Every call's origin in
level pixels, `llround(slideRect().x / scaleX)`, is computed at `flush`, from the
final scale. `flush` re-validates every call against it and refuses to publish
when one is inconsistent. The raster's extent is the maximum of `origin + width`
(and of `origin + height`) over the written tiles, with its origin at (0, 0);
area beyond the extent reads as zero, as unwritten area does. `writeTile` throws
`InvalidArgumentError` naming the field for: a null view; a plane count or plane
type other than the declared one; a level other than the first tile's; a scale
outside the tolerance; a negative origin; or an extent beyond 2³¹−1.
**Known limitation:** `BlockView` carries integer geometry only. For a level
scale that is not integral and not representable as `slideRect().width /
width()`, a tile's placement can therefore drift from the true level geometry by
about *x*·Δ*s*/*s* level pixels, where Δ*s* is the error of the scale taken from
the integers. Writes and reads through the same view geometry stay
self-consistent, so a stage that reads back what it wrote sees no drift. The real
fix is for `BlockView` to carry the exact scale, a change to `core` and outside
this module.

**Accumulation and memory (S46, as amended).** `writeTile` is ThreadSafe. It
spools the **whole call**: its raw `slideRect` and size, with each plane cut
into 512×512 pieces on a grid local to the call (pieces on its right and bottom
edges are smaller) and each piece compressed as its own zlib stream at level 1
outside any lock but a shared lifecycle lock; the streams are then appended to
the `.spool` file under the writer's mutex, which also guards a memory-resident
index (`detail::SpoolEntry`, about 72 bytes per call, plus 16 bytes per piece
per plane). The pieces are not aligned to the level's 512 grid, because where a
call lies depends on the scale, which is final only at `flush`. At `flush` the
spool composes the grid tiles one at a time, row by row: for each tile, every
call that touches it in append order, and of that call only the pieces the tile
meets, each decoded row by row only as far as the tile needs. A piece meets at
most four grid tiles, so it is decoded at most four times, and the decode work
is at most four times the call's size whatever its shape. When calls overlap,
the later append wins. The pipeline writes disjoint tiles; overlap is the
caller's misuse, never corruption. Page 0 holds one 512×512 tile per plane, one
piece row and a 64 KiB read buffer, one inflate stream at a time (zlib's default
32 KiB window plus its state, about 7 KiB), and one scratch tile for the
encoder; each later page holds four source tiles and one output tile. None of
this is charged to `MemoryBudget`, which `storage` does not hold.

**One live writer per raster, and the publish protocol (S47).** A live writer
is one that has not been flushed or destroyed. `writerForStage` throws
`InvalidArgumentError` when the raster already has a live writer, or when its
row records a publish by a stage other than `stage` — the row's flag, as the
publish transaction checks it, not `isPopulated`, so a store copied without its
`-rasters` directory is refused here rather than after a whole pyramid is
built; also for an unknown stage or raster; and `IoError` on a `ReadOnly`
store. **It appends no event and opens no transaction.**
It only allocates the generated name and opens the spool. `flush` runs in order:
fix the scale and re-validate every call (S45); compose and write the TIFF
(S41–S43); close it; `fsync` it (on macOS `F_FULLFSYNC`, falling back to
`fsync`; on POSIX its directory too, skipped with a `Debug` log where the
filesystem cannot sync a directory: `EINVAL`, `EBADF` or `ENOTSUP`); delete the
spool; then one write transaction, committed with `synchronous=FULL` (3.2).
That transaction **re-checks ownership** and throws `InvalidArgumentError`,
publishing nothing, when another stage populated the raster since
`writerForStage` looked; otherwise it sets the row's `writer_stage_id`, `level`,
scales, `width`, `height`, `file_name`, `bytes` (the file's size) and
`populated = 1`, appends `RasterWritten`, and `notifyCommitted` follows. When the
same stage re-runs a populated raster, the old file is deleted **after** that
commit, which is durable by then, so neither a reader nor a power loss ever
leaves the row pointing at nothing. `flush` is terminal: a
second `flush` is a no-op, and `writeTile` after `flush` throws
`InvalidArgumentError`. A `flush` with zero tiles deletes the spool, publishes
nothing and appends no event. If `flush` fails, it deletes its partial files
where it can, leaves the row untouched, and rethrows. **The destructor never
publishes.** It deletes the spool and any partial TIFF, and logs at `Warning`
when tiles were abandoned: a stage that fails must leave a declared, unpopulated
raster (`04-workspace.md` 4.4), so publishing from a destructor would be wrong.
The writer is a client of the store's gate, and **`Store::close` abandons it the
same way**. Once the store is closing, `writeTile` and `flush` are refused as
`ObjectWriter::emit` is, with `IoError` `store is closed`, so closing never
starts a pyramid; a `flush` already running when `close` begins holds the
writer, and `close` waits for it to finish publishing. After `close`,
`writeTile` and `flush` throw the same `IoError`.

**Declarations and registry reads (S48).** `declare` throws
`InvalidArgumentError` for: a null or empty name; a duplicate name (rasters have
their own namespace, compared exactly, so a layer and a raster may share a name);
`DataType::Unknown` or an out-of-range type; a `planeCount` outside 1..65535 (the
TIFF `SamplesPerPixel` limit); or an unknown compression. It inserts the row and
appends `RasterDeclared`, which carries the raster, in **one transaction**; the
event belongs to `declare`, not to `writerForStage`. Ids number from 1 and are
never removed. `name`, `planeType`, `planeCount`, `writerStage`,
`writtenAtLevel`, `writtenScale` and `at` throw `InvalidArgumentError` on an unknown id or
index; `writerStage`, `writtenAtLevel` and `writtenScale` also when the raster is not
populated. `writtenScale` is the row's `scaleX`, which for a raster coarser than its level,
such as the grid of `object.density`, is not the level's scale.
**`isPopulated` is the row's flag AND the file exists** (`std::filesystem::exists`
with an `error_code`, so it stays `noexcept`): a store file copied without its
`-rasters` directory yields declared, unpopulated rasters. `bytesOnDisk` is the
row's `bytes` when populated and 0 otherwise, and `totalBytesOnDisk` sums it.
The registry caches its rows on a `rasters_revision` counter in `meta`, bumped
inside every transaction that changes a raster row — `declare`, a publish and a
discard — exactly as `LayerRegistry` caches on `layers_revision`; it never keys a
cache on `COUNT(*)`, which a publish or discard does not change. Closed and
read-only behaviour is that of the other registries (3.2).

**`sourceFor` (S50).** An unknown raster throws `InvalidArgumentError`. An
**unpopulated** raster returns a source that fills zeros. A populated raster's
source is bound to the file named in the row at the moment `sourceFor` is called,
and it keeps that file open while it lives; a later re-run or discard does not
move it. `sourceFor` validates the file against the row and the layout above —
its pages, sample type, plane count and that it is tiled — and throws `IoError` on a
mismatch, which is stricter than the row alone would require. `planeType()` and
`planeCount()` are the declared ones. `fillTile(view)` throws
`InvalidArgumentError` unless the view has exactly `planeCount()` planes of
`planeType()` and a derivable scale, and throws `IoError` naming the file when it
cannot be read; a file unlinked while the source holds it open stays readable
(POSIX). **Page choice:** let `t = min(slideRect().width / width(),
slideRect().height / height())`. Take the coarsest page *k* with `scaleX·2^k ≤
t·(1 + 1e-9)`, or page 0 when none qualifies (the view is finer than the raster
was written, which up-samples rather than failing). **Sampling** is nearest: the
level-0 centre `x0 + (i + 0.5)·tx` maps to page pixel `floor(centre / (scaleX·2^k))`,
and likewise for y. Pixels outside the page's extent read 0. The view's `level()`
number is ignored; only its geometry counts. A source is ThreadSafe, keeps a pool
of read handles, one per concurrent caller, opened on demand, and caches the TIFF
tiles each call decodes. It needs nothing of the store once made, and may outlive
it.

**Discard, and the sweep (S51).** `discardRasterOfStage(StageId)` throws
`InvalidArgumentError` for an unknown stage and `IoError` on a `ReadOnly` store.
For each raster whose row `writer_stage_id` equals the stage, ascending by id, in
**one** transaction it clears `populated`, `file_name`, `bytes`, `level`, the
scales, `width`, `height` and `writer_stage_id`, and appends one `RasterDropped`
per raster; then it commits, with `synchronous=FULL` (3.2), and notifies. The
files are deleted **only after the commit**, which is durable by then. A deletion that fails (on Windows, a file still open in a live source)
is logged at `Warning` and leaves an orphan for the sweep, while the open source
keeps reading the old pixels. A stage with no raster is a no-op with no event. A
live writer of that stage is unaffected: its later `flush` publishes as usual.
`removeUnreferencedFiles()` deletes every regular file in `directory()` whose name
is 32 lowercase hex digits followed by `.tif` or `.spool`, which is not the
`file_name` of any row and is not owned by a live writer of this store. It returns
the bytes reclaimed; other names are never touched; a missing directory returns 0;
a file that fails to delete is logged at `Warning` and not counted, and neither
is one another deleter removed first. It throws `IoError` on a `ReadOnly` or
closed store, and when the directory cannot be inspected or listed. `Workspace::open` calls it beside its
scratch clear and reports the result (`04-workspace.md` 4.1).

**Events (S49).** `RasterDeclared`, `RasterWritten` and `RasterDropped` carry the
raster (`Event::raster()`, 3.9). `RasterWritten` also carries the stage, the
number of tiles written and the union of the written tiles' level-0
`slideRect`s; `RasterDropped` carries the stage that had written the raster.

**One writing stage per raster, enforced.** Objects from two stages coexist in
a layer because they are distinct rows. Tiles from two stages overlap in one
image and there is no merge rule, so `writerForStage` refuses a second stage
while a raster is populated by a first, and the publish transaction re-checks it.
A caller wanting two contributions declares two rasters.

### Writing a raster is the one durable operation that is not a transaction

Everything else here commits in a single SQLite transaction, which is what
UR-OBS-2 rests on: an event and its data commit or fail together. A raster is
a file, and no file write is atomic with a transaction. This is stated rather
than assumed, because the failure modes are real and the recovery has to be
designed:

1. `writerForStage` allocates a **generated file name** and opens the spool. It
   appends no event: `RasterDeclared` was appended by `declare`. The name is
   never derived from the raster's name, so a re-run cannot collide with the
   file its previous attempt left behind.
2. Tiles accumulate into the spool, a private file beside the future TIFF. The
   registry row still says `isPopulated == false`, so nothing reads it.
3. `flush` builds the pyramid, closes the file, and **then** commits one
   transaction setting the row's file name, size, level and population flag, and
   appending `RasterWritten`.

The window is between 2 and 3. A crash there leaves a spool or a complete or
partial file that no row references, and `isPopulated` stays false — so a reader
sees a declared, unpopulated raster, which is a legal state, rather than a
corrupt one. **`Workspace::open` sweeps unreferenced raster files**
(`removeUnreferencedFiles`), the way it already clears the scratch subdirectory,
and reports the bytes reclaimed. Discard runs the same way in reverse: clear the
row and commit first, delete the file after, so a crash leaves an orphan for the
sweep rather than a row pointing at nothing.

The asymmetry is deliberate. An orphaned file costs disk and is recoverable; a
row pointing at a missing file is a store that lies about its own contents.

**Size is reported because nothing else governs it.** `bytesOnDisk` and
`totalBytesOnDisk` exist because the memory ceiling of UR-EXE-2 has no disk
counterpart anywhere in this design, and raster layers are the first feature
able to add tens of gigabytes to a workspace without the caller doing anything
that looks expensive.

**Archiving now means the directory, not the file.** UR-STG-9's unit was a
single `.store`; with rasters the workspace directory is the artifact, and
copying the store file alone yields a workspace whose rasters are all
declared and unpopulated. That is a consequence worth stating plainly rather
than discovering: it is legal, it is detectable, and it is not what the person
copying the file intended.

**Compatibility is pinned structurally.** No test in this module opens a persisted
raster in SlideIO, because nothing here links SlideIO. A raw libtiff read checks
every tag listed under the file layout instead, and the first SlideIO open of a
persisted raster belongs to the first test executable that links SlideIO
(`workspace` or `reporting`).

## 3.9 Event journal — `storage/event_journal.hpp`

```cpp
class Event {
public:
    Event() noexcept;                      // reads as no event: sequence 0
    Event(const Event& other);
    Event(Event&& other) noexcept;
    Event& operator=(const Event& other);
    Event& operator=(Event&& other) noexcept;
    ~Event();

    int64_t   sequence() const noexcept;
    EventKind kind() const noexcept;
    int64_t   timestampUnixMs() const noexcept;

    StageId stage() const noexcept;        // invalid where not applicable
    LayerId layer() const noexcept;
    LabelId label() const noexcept;

    int64_t objectCount() const noexcept;  // ObjectsAdded / EdgesAsserted /
                                           // RasterWritten (tiles) /
                                           // StageDiscarded; otherwise 0
    Rect64  boundingBox() const noexcept;  // union bbox of the batch
    StageStatus stageStatus() const noexcept;  // StageStateChanged
    RasterId raster() const noexcept;      // RasterDeclared / RasterWritten /
                                           // RasterDropped; otherwise invalid
};

class EventCursor {
public:
    virtual ~EventCursor();

    /// Waits up to timeoutMs for the next event. Returns false on timeout.
    /// Pass 0 to poll without blocking, -1 to wait indefinitely.
    virtual bool next(int32_t timeoutMs) = 0;
    virtual const Event& current() const = 0;

    /// The sequence last returned. Persist it to resume in a later process.
    virtual int64_t position() const = 0;
    virtual void close() = 0;
};
using EventCursorPtr = std::shared_ptr<EventCursor>;

class EventJournal {
public:
    static const int64_t kFromBeginning;   // -1: replay everything retained
    static const int64_t kFromNow;         // -2: only events after subscribing

    ~EventJournal();
    EventJournal(const EventJournal&) = delete;
    EventJournal& operator=(const EventJournal&) = delete;

    int64_t oldestSequence() const;
    int64_t newestSequence() const;

    /// Begins at the first event with sequence > fromSequence. Throws
    /// InvalidArgumentError naming both positions if it has been truncated away,
    /// and naming it, newestSequence() and the store if it is beyond the newest
    /// event (a position from another store, or from a recreated one).
    EventCursorPtr subscribe(int64_t fromSequence);

    /// Discards events below `sequence`. Objects, edges and stage state are
    /// unaffected.
    void truncateBelow(int64_t sequence);
    int64_t eventCount() const;
};
```

**Thread-safety:** `EventJournal` is ThreadSafe; `EventCursor` is
ThreadConfined; `Event` is ThreadCompatible. **Requirements:** UR-OBS-2 to
UR-OBS-7, decision 6.

**Positions.** Sequences start at 1 and are never reused (`AUTOINCREMENT`).
`newestSequence()` is the last sequence ever assigned, or 0, and truncation
does not lower it. `oldestSequence()` is the smallest retained sequence, or
`newestSequence() + 1` when none is retained. `subscribe(f)` for `f >= 0`
throws `InvalidArgumentError` when `f + 1` is below the truncation watermark,
and when `f` is beyond `newestSequence()`; any negative `f` other than the two
constants throws too. A cursor's `position()` is the sequence last returned,
or the resolved start before the first `next()`. `next(t)` with `t < -1`
throws.

**Truncation.** `truncateBelow(s)` deletes every event below `s` and records
the watermark in `meta`, in one transaction. The watermark only rises, and **a
value beyond `newestSequence() + 1` is clamped to `newestSequence() + 1`**:
recording it as given would make `kFromBeginning` and later subscriptions skip
events that had not yet been assigned. A cursor already open is not moved past
a truncated range silently either — its next `next()` throws
`InvalidArgumentError` naming its position and the new start (UR-OBS-7).

**What an event carries.** A batch kind carries its count and union bounding
box; `StageDiscarded` carries the number of objects removed; every other kind
carries a count of 0 and an empty bounding box, except the raster kinds below.
`LayerDeclared` names the layer, `LabelAdded` the label, and `StageStateChanged`
the stage and the status it entered. **The raster kinds carry the raster**
(`Event::raster()`, invalid for every other kind and for a moved-from event):
`RasterDeclared` carries it alone; `RasterWritten` carries it with the stage,
`objectCount` = the tiles written, and `boundingBox` = the union of the written
tiles' level-0 `slideRect`s; `RasterDropped` carries it with the stage that had
written it.

Events are rows in the store, not messages sent to subscribers. Subscription is
a cursor over `seq` — a subscriber holds one integer and asks for events above
it. That single property produces late join, replay from any point, resumption
after a subscriber restart, survival of a writer crash, and any number of
independent subscribers the writer knows nothing about. There is no subscriber
list, so an additional observer costs the writer nothing.

Events carry enough to decide whether to look further — kind, stage, layer,
count, union bounding box — and never geometry. A viewer whose viewport misses
the bounding box does nothing; one that intersects it issues an ordinary
spatial query through `ObjectStore`. The journal stays small and the expensive
path stays the one already designed (UR-OBS-5).

A subscriber falling behind a fast writer causes no backpressure and no drops.
Its next `next()` simply has more rows waiting, which it may coalesce — a
thousand `ObjectsAdded` events for one layer become one redraw.

An event cursor holds one connection for its lifetime and reads the journal in
pages, each page in its own read transaction, so events committed meanwhile
become visible to it. It may outlive its `Store`; `next()` then throws
`IoError`.

`next(timeoutMs)` waits on the local signal when `eventSignalEnabled` and falls
back to the poll interval otherwise. **Correctness never depends on the
signal**: a cursor re-reads the journal after every wait and no wait exceeds
`eventPollIntervalMs`, so a missed signal makes a subscriber late by at most
one interval, never wrong, and a polling-only subscriber observes the
identical sequence (UR-OBS-6). The transport is local to the machine and the
library opens no network socket:

- The signal is named from a random 128-bit `store_uuid` written to `meta` at
  creation, never from the path.
- **Windows:** a manual-reset named event, `Local\slideio-processor-<uuid>`,
  set by the writer after every commit that appends an event and reset by a
  waiter that wakes. It wakes every waiter. Every handle creates or opens it,
  and the system destroys it with its last handle.
- **Linux:** a POSIX named semaphore, `/slideio-processor-<uuid>`, mode 0600,
  posted after every such commit; waiters use `sem_timedwait` and drain with
  `sem_trywait`. **Only the writer creates the name**, and unlinks it on
  close; a reader only opens an existing name, retrying at most once per wait
  until a writer appears, so a reader never leaves a semaphore behind.
  **Known limitation:** one post wakes one waiter, so when several cursors
  wait on one store, the others fall back to their poll interval for that
  commit.
- **macOS:** no signal, since `sem_timedwait` does not exist there;
  subscribers poll at `eventPollIntervalMs`.

A signal that cannot be opened is logged at `Warning` and never thrown; the
cursor polls.

## 3.10 Stage state reader — `storage/stage_state_reader.hpp`

```cpp
class StageStateReader {
public:
    ~StageStateReader();
    StageStateReader(const StageStateReader&) = delete;
    StageStateReader& operator=(const StageStateReader&) = delete;

    int32_t count() const noexcept;
    StageId at(int32_t index) const;
    bool    find(const char* name, StageId& out) const noexcept;

    const char* name(StageId stage) const;
    StageStatus status(StageId stage) const;
    bool        isStale(StageId stage) const;
    const char* configuration(StageId stage) const;     // JSON, "" if none
    int64_t     completedAtUnixMs(StageId stage) const; // 0 if never completed
    int64_t     staleSinceUnixMs(StageId stage) const;  // 0 if not stale, or unknown
    const char* outcome(StageId stage) const;           // how it ended, "" if none
    const char* counters(StageId stage) const;          // JSON object, "" if none

    int32_t dependencyCount(StageId stage) const;
    StageId dependencyAt(StageId stage, int32_t index) const;
    int32_t writtenLayerCount(StageId stage) const;
    LayerId writtenLayerAt(StageId stage, int32_t index) const;
};
```

**Thread-safety:** ThreadSafe. **Requirements:** UR-STG-4, UR-STG-2,
UR-STG-10.

Read side only. Declaring, running and invalidating stages belong to
`workspace`, which writes through `StageStateWriter` (3.10a); this exists so an
observer can report "nuclei: complete, cells: running" without linking
`slideio-processor-engine` and therefore without loading OpenCV (design 5.1).

UR-STG-4 requires stage state be queryable without running anything, which this
satisfies directly — a `ReadOnly` store answers every method here.

Stages are listed in ascending `StageId`, dependencies in ascending dependency
id, and written layers in ascending `LayerId`. `find` compares names exactly.
Members taking a stage throw `InvalidArgumentError` for an unknown one.

**`staleSinceUnixMs` is when the stage's stale flag was last set** (3.10a,
`setStale`). It is 0 for a stage that is not stale, for a flag set before the
store was upgraded to version 2, and for every stage of a version 1 store opened
`ReadOnly`, which has no such column (3.12, "Version 2"). A handle that opened a
version 1 store `ReadOnly` keeps reporting 0 (and `formatVersion` 1) even after
another process migrates the file; the stages it sees as stale get the cautious
cause (04, 4.5, "The reverse answer").

**`outcome` and `counters` are what the writer stored** (3.10a), returned under
the same pointer rule as `configuration`. Both are "" when nothing was recorded,
and always on a version 1 or 2 store opened `ReadOnly`, which has no such
columns. **Requirements:** UR-EXE-10.

**`configuration` returns a pointer that stays valid while the reader lives**,
and always holds the value that call read: a later change is seen by a later
call, which returns a different pointer. The reader therefore retains every
distinct configuration value it has read until it is destroyed. That growth is
bounded by the number of configuration changes a long-running viewer observes,
and is a known cost of returning `const char*` from a value another process can
change.

## 3.10a Stage state writer — `storage/stage_state_writer.hpp`

```cpp
class StageStateWriter {
public:
    ~StageStateWriter();
    StageStateWriter(const StageStateWriter&) = delete;
    StageStateWriter& operator=(const StageStateWriter&) = delete;

    /// Adds a stage in status Pending, not stale, never completed.
    StageId declare(const char* name, const char* configurationJson);
    /// Sets the status and appends StageStateChanged.
    void setStatus(StageId stage, StageStatus status);  // as setStatus(stage, status, "")
    void setStatus(StageId stage, StageStatus status, const char* outcome);
    void setCounters(StageId stage, const char* countersJson);
    void setStale(StageId stage, bool stale);
    void setConfiguration(StageId stage, const char* configurationJson);
    void addDependency(StageId stage, StageId dependsOn);
    void clearDependencies(StageId stage);
    void addWrittenLayer(StageId stage, LayerId layer);
    /// Committed setStatus and setStale calls since the store opened; in memory.
    uint64_t revision() const noexcept;
};
```

Returned by `Store::stageStateWriter()`.
**Thread-safety:** ThreadSafe; writes are serialised. **Requirements:**
UR-STG-4, UR-STG-2, UR-OBS-5.

**The write side of 3.10 is public, and `workspace` writes stage rows only
through it.** Declaring, running and invalidating stages stay `workspace`'s
decisions (`04-workspace.md`); this class is only how they reach the store, so
that `workspace` never touches the store's tables directly.

Every member is one write transaction (or joins the thread's `Batch`, below). Every member throws `IoError` on a
closed or `ReadOnly` store — on a `ReadOnly` store the writer exists and
refuses everything — and `InvalidArgumentError` for an unknown stage.

- `declare` numbers stages from 1. Names are unique and compared exactly; a
  null, empty or duplicate name throws. A null configuration is stored as
  `""`. **No event is appended**: a stage that has not changed status has
  nothing to report.
- `setStatus` appends `StageStateChanged` in the same transaction. **Entering
  `Complete` sets `completedAtUnixMs` to now, and re-entering it refreshes the
  time**; no other transition changes it. **An unchanged status still appends
  an event**: every `setStatus` call is a transition the journal records.
- Every `setStatus` replaces the stored outcome; null stores "". `setCounters`
  stores its text as given, not parsed, and appends `StageStateChanged` with the
  stage's present status; no status change touches the counters. What the runner
  records is in `stage_runner.hpp` (UR-EXE-10).
- `setStale` and `setConfiguration` append no event. **`setStale(stage, true)`
  records the stale-since time** (now, on the clock of `completedAtUnixMs`) only
  when the flag was clear; a flag already set keeps its time.
  `setStale(stage, false)` clears both. It is one `UPDATE`, and no other write
  changes either column.
- `addDependency` and `addWrittenLayer` are idempotent. A stage cannot depend
  on itself, and the pixel layer cannot be written. `clearDependencies`
  removes every dependency of a stage.
- `revision` counts the `setStatus` and `setStale` calls this writer has
  committed since the store opened, advanced after each commit; it is held in
  memory, not stored, and never throws. With the exclusive writer lock this is
  the only writer of statuses, completion times and stale flags while the store
  is open, so `StageRegistry` keys the staleness causes it caches on it
  (`04-workspace.md` 4.5; PR #17 review).

### `StageStateWriter::Batch`

```cpp
class StageStateWriter::Batch {
public:
    explicit Batch(StageStateWriter& writer);  // takes the write lock, BEGIN IMMEDIATE
    ~Batch();                                  // rolls back unless committed; never throws
    void commit();
    // Not copyable or movable.
};
```

**One transaction across several writes of one thread.** A `Batch` makes
`workspace`'s `declare` all or nothing (`04-workspace.md`): readers, and other
processes, see none of its writes before `commit()` and all of them after.

- **Opening.** The constructor takes the store's write mutex and runs
  `BEGIN IMMEDIATE`. It throws `IoError` on a closed or `ReadOnly` store, and
  `InvalidArgumentError` when the calling thread already holds a batch on the
  store: batches do not nest.
- **Joining.** While a batch is open, a write by the same thread to that
  store joins it instead of locking and committing:
  `SAVEPOINT`, then `RELEASE` on success. A write that throws is rolled back to
  its savepoint, released, and rethrows the exception it throws outside a
  batch, so **a failed write undoes only itself** and the batch can still
  commit. This is in `StoreImpl::runWriteTransaction`; the owning thread id is
  an atomic, so other threads compare it without a lock.
- **For `StageStateWriter` writes.** A rollback undoes only the SQL rows,
  not what a writer keeps in memory about a write that joined. A writer that
  buffers is not safe in a batch: `ObjectWriter::flush`, for one, moves its
  pending objects to its committed count once its write returns, so after a
  rolled-back batch it would have lost them and report a wrong count. The
  batch is for `StageStateWriter` writes.
- **Reads do not see the batch.** Reads, including those on the batch's own
  thread, go through pooled read connections, so they see none of the batch's
  writes before `commit()` and all of them after.
- **Durable writes refused.** A write that commits durably
  (`withDurableWriteTransaction`, as `RasterRegistry::discardRasterOfStage`
  does, 3.8) throws `InvalidArgumentError` "`<operation>`: a durable write
  cannot join a batch" on the batch's thread: `synchronous` cannot change inside
  a transaction. The batch is unaffected.
- **A transaction SQLite aborted.** On some errors (`SQLITE_FULL`, `IOERR`,
  `NOMEM`, `BUSY`, `INTERRUPT`) SQLite rolls back the whole transaction, not
  only the statement. The failing write throws; the batch notices the
  connection is no longer in a transaction, so every later write in it and
  `commit()` throw `IoError` "the batch's transaction was rolled back", and
  nothing of the batch is stored. Without this a later join's `SAVEPOINT`
  would start a transaction of its own and commit alone.
- **Other threads** wait on the write mutex until the batch ends, as they wait
  for any write.
- **`commit()`** runs `COMMIT`. When that fails it rolls back and throws
  `IoError`; the batch has ended either way. A second call, or a call from a
  thread other than the batch's, throws `InvalidArgumentError`. The destructor
  rolls back an uncommitted batch and releases the lock; run on another thread,
  it cannot release the lock, so it logs an `Error`, does not roll back, and
  the lock stays held.
- **Notifications are deferred.** `notifyCommitted()` called on the batch's
  thread only records that a post is due; `commit()` posts once after `COMMIT`,
  and a rollback posts nothing. So a subscriber is never woken for events that
  never committed.
- **`revision()`** still counts every `setStatus` and `setStale` call. It may
  count a change a batch then rolled back, but never misses a committed one;
  callers re-read when it moves, so an extra count costs a re-read only.
- **Thread rule and `close()`.** Create, commit and destroy a batch on one
  thread. `Store::close()` takes the write mutex, so it waits for a batch held
  by another thread; a batch held by the thread that calls `close()` deadlocks
  it, so none may be open there.

## 3.11 GeoJSON import — `storage/geojson_import.hpp`

```cpp
class ImportResult {
public:
    ImportResult() noexcept;                   // reads as an import of nothing
    ImportResult(const ImportResult&);
    ImportResult(ImportResult&&) noexcept;
    ImportResult& operator=(const ImportResult&);
    ImportResult& operator=(ImportResult&&) noexcept;
    ~ImportResult();

    int64_t objectsImported() const noexcept;
    int32_t labelsRegistered() const noexcept;
    int32_t featuresSkipped() const noexcept;
    ImportPolicy policyApplied() const noexcept;

    /// True when the file was a FeatureCollection with a "provenance" object.
    bool hasSourceProvenance() const noexcept;
    /// The file's record, via Provenance::restored(); a default Provenance
    /// when hasSourceProvenance() is false.
    const Provenance& sourceProvenance() const noexcept;
};

class GeoJsonImporter {
public:
    GeoJsonImporter(Store& store, LayerId targetLayer, StageId assertingStage);
    ~GeoJsonImporter();
    GeoJsonImporter(const GeoJsonImporter&) = delete;
    GeoJsonImporter& operator=(const GeoJsonImporter&) = delete;

    static void validate(const Store& store, const char* path,
                         ImportPolicy policy, const CancellationToken& token);

    ImportResult import(const char* path);
    ImportResult import(const char* path,
                        ProgressObserver* observer,
                        const CancellationToken& token);
};

/// Reads the first polygon of a GeoJSON file as a processing ROI. No store
/// is involved; the result is passed to PipelineSpec::restrictToPolygon.
Polygon importRoiPolygon(const char* path);
```

`validate` reads the whole file and checks that it parses and, under `Strict`,
that the vocabulary holds every classification; it writes and registers nothing
(UR-RES-20).

**Thread-safety:** ThreadConfined. **Requirements:** UR-RES-8, UR-RES-13,
UR-RES-19, UR-RES-20, UR-IMG-5, decision 3.

Import lives here rather than in `reporting` because it is an input, not a
report, and because UR-RES-19's policy has to run next to the vocabulary
registry that enforces it (decision 3). It reads through `core::GeoJsonReader`,
so there is one GeoJSON parser in the library, not two.

Under `Strict`, a label belonging to neither the standard nor the workspace
vocabulary aborts the import with a diagnostic naming the label. Under
`Permissive`, it is registered as workspace-local with origin
`ImportRegistered`, so a consumer can later tell a label that was declared from
one that merely arrived (UR-RES-19).

Imported objects carry the target layer as a property of the object itself, so
they are returned by a layer query alongside objects written by a stage even
though no stage produced them (UR-RES-13).

`importRoiPolygon` is the UR-IMG-5 path: a QuPath-exported annotation becomes a
processing ROI without any store being involved.

**What `core::GeoJsonReader` now provides, and what import does with it.** The
reader gained three things for this module (`01-core.md` 1.14). It reads
QuPath's pre-0.3 array-form `properties.measurements` as `measurements.<name>`
properties, so such a file imports its measurements. It exposes the file's
`provenance` member through `provenance(Provenance&)`. And it counts, in
`featuresSkipped()`, the features it skipped with a warning for null, missing,
empty or unsupported geometry.

**Import never writes the store's provenance.** A store's provenance describes
the slide it analyses, and the file's may describe another slide or scene; only
the caller can tell. Overwriting it, or guessing "fresh store", would be silent.
`ImportResult` instead carries `hasSourceProvenance()` and `sourceProvenance()`,
restored through `Provenance::restored` as 3.2 does, and a default
`Provenance` when the file has none. Diagnostics never copy a provenance field.

**The importer.** The constructor throws `InvalidArgumentError` for an unknown,
pixel or dropped target layer or an unknown stage, and `IoError` on a `ReadOnly`
store. Both layer kinds are accepted. `import` reads the file twice.

- **Pre-pass.** It counts the features, for progress. Under `Strict` it also
  resolves every non-empty classification through `vocabulary().find`, and
  throws `InvalidArgumentError` naming the first unresolvable label and its
  feature index **before anything is written**.
- **Import pass.** It emits through `objects().writerForStage(stage)`, so every
  `emit` check applies (3.5). Each object gets the target layer, whatever the
  feature's own `layer` says; its geometry; the label from `classification()`,
  where empty means unlabelled and, under `Permissive`, an unresolved label is
  registered with origin `ImportRegistered` and appends `LabelAdded`; and every
  `measurements.<name>` property parsed locale-independently as a finite double
  with unit `Dimensionless`, since GeoJSON carries no unit. A non-numeric value
  skips that measurement with a Warning naming the feature index and the
  measurement name. Other properties and the `labels` array are not imported.
- **Skipped features.** `featuresSkipped` is `reader.featuresSkipped()` plus the
  features whose `next()` threw a geometry error, each skipped with a Warning
  naming its index. A geometry error is told from a parse error by the reader's
  message prefix (`GeoJsonReader: feature `), a coupling that a test pins. A
  parse or read error ends the import.
- **Feature indices** are 0-based positions in the file's feature list, as
  `GeoJsonReader::featureIndex()` numbers them: a non-object entry of a
  `features` list takes an index (the reader logs it as skipped) but is not
  counted in `featuresSkipped` or in progress. The importer's messages and the
  reader's therefore name a feature by the same index.
- **One Warning per skipped feature.** The pre-pass turns the reader's own
  warnings off (`GeoJsonReader::setWarningsEnabled(false)`) and logs nothing
  itself, so each skip is logged once, by the import pass, although the file
  is read twice.
- **Anchor collisions are fatal**, never silently dropped (3.5).
- **Progress and cancellation.** Progress is reported after each committed batch
  and at the end, as `onProgress(stage name, done / total, done, total)` in
  features. Cancellation is checked per feature in both passes and throws
  `CancelledError` after flushing.
- **Partial writes.** Any failure after the pre-pass leaves the committed batches
  attributed to the stage. The import never changes stage state, so the caller's
  failure handling, `discardStage`, removes them.
- **Registering labels.** `GeoJsonImporter` reaches the vocabulary's registration
  through `detail::storeImplOf`, a library-internal function that is not
  exported and sits beside the test seam `detail::trackForCloseTesting`; both
  are befriended by `Store`.

`ImportResult` holds `objectsImported` (objects committed), `labelsRegistered`
(labels newly registered, always 0 under `Strict`), `featuresSkipped` (as
above, saturated at the `int32_t` maximum), `policyApplied`
(`vocabulary().importPolicy()` at call time) and the provenance members.

**`importRoiPolygon`** returns the full geometry, every ring and hole, of the
**first feature with supported geometry**. A geometry error on that feature
propagates as `InvalidArgumentError`; it does not fall through to a later
feature. It throws `InvalidArgumentError` for a null path and for a file with no
such feature (`importRoiPolygon: the file holds no polygon`), and `IoError` when
the file cannot be opened.

**What import does not do.** It places every feature in one target layer and
imports no parent edges, so a hierarchy exported by `reporting` does not
round-trip through import (UR-RES-15, a Should). That is left for `reporting`
and `workspace`.

## 3.12 Schema and format

Written for reference; the DDL itself lives in the implementation (`src/storage/detail/schema.cpp`). The first
part created every table below down to `measurements`, plus `events`; the second
added the edge and annotation tables and two `layers` columns; the third added
`rasters`, `events.raster_id` and the `rasters_revision` meta key to the same
creation DDL, under the same `format_version`, and then froze it (see the note at
the top). A store created before the second part lacks the added tables and
columns and is unsupported; nothing migrates it, and the same holds for one
created before the third.

**Version 2** adds one column, `stages.stale_since_ms INTEGER NOT NULL DEFAULT 0`,
the last of `stages`: when the stale flag was last set, 0 when it is clear or
the time is not known (3.10, 3.10a). The creation DDL declares it with exactly the
text `ALTER TABLE stages ADD COLUMN stale_since_ms INTEGER NOT NULL DEFAULT 0`
leaves in `sqlite_master`, so a migrated store and a fresh one hold identical
schema SQL; the `store-v2.schema.sql` snapshot test of a migrated v1 golden store
proves it. That test skips the three R\*Tree shadow-table lines, whose `sql` the
migrated store keeps as the SQLite that created it wrote them, so a snapshot
regenerated after a SQLite upgrade does not fail it. **A writable open of a
version 1 store migrates it** after the format check and before anything else
uses the store: one durable transaction (`synchronous=FULL` for its commit)
reads `meta.format_version` again, since the open read it before taking the
writer lock and another writer may have upgraded the store in between, and,
when it is still 1, runs that `ALTER TABLE` and sets `meta.format_version` to 2.
The same open then goes on to version 3, below. Flags set
before the migration read 0. If the transaction fails it rolls back, the store
stays at version 1, and the open throws `IoError` after releasing its
connection and the writer lock. **A `ReadOnly` open of a version 1 store changes
nothing:** `formatVersion()` reports 1, and `StageStateReader` reads without the
column, `staleSinceUnixMs` answering 0. No writer exists on a version 1 store,
since a writable open migrates it.

**Version 3** adds two columns after `stale_since_ms`, `stages.outcome TEXT NOT
NULL DEFAULT ''` and `stages.counters TEXT NOT NULL DEFAULT ''`, and the
`StageStatus` value `Cancelled` (4). The creation DDL declares the columns with
the text the two `ALTER TABLE` statements leave in `sqlite_master`, and the v3
tests compare a migrated store with `store-v3.schema.sql`, again apart from the
three R\*Tree shadow-table lines. **The migration chain is v1 to v2 to v3.** A
writable open of a version 1 store runs both steps in that one open, and a
version 2 store runs the second. Each step is its own durable transaction that
re-reads `meta.format_version` under the writer lock. A step that fails rolls
back, leaves the store at the version it had before that step, and makes the open
throw `IoError`. A `ReadOnly` open of a version 1 or 2 store changes nothing, and
`outcome` and `counters` answer "". **A migrated store is version 3, and a
library that reads only an older version refuses it**; archive a copy before a
writable open if an older release must still read it.

| Table | Holds |
|---|---|
| `meta` | Key–value, `WITHOUT ROWID`: `format_version`, `vocabulary_version`, `provenance`, `import_policy`, `journal_truncated_below` (starts at 1), `store_uuid`, `pixel_size_override_um` (a REAL; present only while a level-0 pixel size override is stored, 3.2), `layers_revision` (bumped by every `layers` mutation; the registry cache key, 3.3), `rasters_revision` (bumped by every `rasters` mutation: declare, publish and discard; the registry cache key, 3.8) |
| `layers` | Name, kind, parent, depth, dropped flag, coarsest analysis level, `ever_populated` (set by an `ObjectWriter` commit, never cleared; 3.3) and `dropped_object_count` (objects deleted by `dropPrimitive`; 3.3) |
| `labels` | Name, origin, `ontology_ref` (reserved, empty in v1 — 02 §2.2). No recognised flag: `isRecognised` is computed (3.4) |
| `stages` | Name, status, stale flag, configuration, completion time, (version 2) `stale_since_ms`, when the stale flag was last set (0: not stale, or not known), and (version 3) `outcome`, how the stage's run ended, and `counters`, the run's counters as one JSON object ('': none recorded) |
| `stage_deps` | Declared dependencies, keyed `(stage_id, depends_on_id)` |
| `stage_layers` | Layers each stage writes, keyed `(layer_id, stage_id)` |
| `objects` | Rowid key (not `AUTOINCREMENT`, so reused after the highest rows are deleted), unique index on `(layer_id, anchor_id)`, stage (indexed), label, exact `int64` half-open bbox, geometry blob |
| `object_rtree` | R\*Tree index over bounding boxes |
| `measurements` | Per-object ordinal, interned name, value and unit, from the producing stage — `WITHOUT ROWID`, keyed `(object_rowid, ordinal)` |
| `measurement_names` | Interned measurement names, shared by `measurements` and `measurement_assertions` (3.7) |
| `label_assertions` | `object_rowid`, `stage_id`, `label_id` — `WITHOUT ROWID`, primary key on all three; labels attached after the object was written (3.7) |
| `measurement_assertions` | `object_rowid`, `stage_id`, `name_id`, `value` (`NOT NULL`), `unit` — `WITHOUT ROWID`, primary key `(object_rowid, stage_id, name_id)` (3.7) |
| `parent_edges` | `child_rowid` (primary key, so one parent per child), `parent_rowid` (indexed), `stage_id` — `WITHOUT ROWID` (3.6) |
| `derived_from` | `derived_layer`, `derived_anchor`, `primitive_layer`, `primitive_anchor`, `stage_id` — `WITHOUT ROWID`, primary key on all five, index on `(primitive_layer, primitive_anchor)`; keyed by `ObjectId` so rows outlive a dropped primitive (3.6) |
| `rasters` | `id`; `name` (`UNIQUE`); `data_type`, `plane_count`, `compression`, `description` (the declaration); `writer_stage_id` (references `stages`, indexed by `rasters_writer`), `level`, `scale_x`, `scale_y`, `width`, `height`, `file_name` (the name only, never a path), `bytes` and `populated`, which describe the published file and are cleared together when it is dropped (3.8) |
| `events` | Sequence (`AUTOINCREMENT`), kind, stage, layer, label, `raster_id` (nullable; set by the three raster kinds, 3.9), count, bbox, stage status, timestamp |

**The identifier a caller sees and the key the table is ordered by are not the
same thing.** `ObjectId` stays exactly what decision 8 defines — layer plus
geometry-derived anchor, stable across tile sizes and worker counts, the only
identifier ever exported or compared (UR-QA-3). The `objects` table is ordered
by **rowid** (not `AUTOINCREMENT`, so reused after the highest rows are deleted;
new rows still append at the end), with a unique index on `(layer_id, anchor_id)`
carrying the logical identity.

That split is a schedule requirement, not a refinement. Inserting ten million
objects keyed physically by a random 64-bit anchor measured **31.6 minutes**
against **7.7 minutes** for monotonic keys — a 4.1× penalty from scattering
random writes across a 2.9 GB table rather than appending to its end — and
UR-EXE-8 allows 30 minutes for segmentation *and* classification together. The
anchor-keyed scheme exceeds the whole budget before a pixel is read.

**The scheme specified above has since been measured against the alternative it
replaces, and it holds.** A second run (2026-10-10, ten million objects, same
slide, same seed and same batch size, so every variant saw an identical anchor
sequence — confirmed by an identical collision count of 71,228 in all three):

| Scheme | Insert | Rate | Store |
|---|---|---|---|
| Anchor **is** the primary key | 25.9 min | 6,435 obj/s | 3.126 GB |
| Anchor PK, each batch sorted by anchor | 30.7 min | 5,432 obj/s | 3.113 GB |
| **Monotonic rowid PK + `UNIQUE(layer_id, anchor_id)`** | **10.8 min** | **15,409 obj/s** | **3.023 GB** |

The unique index gives back **2.39×** of the penalty, which is what this
measurement existed to ask. It costs nothing in space — the store is 103 MB
*smaller* than the anchor-keyed one, because random inserts leave primary-key
pages roughly two-thirds full while appended rowid pages pack nearly full. The
geometry join improves for the same clustered-read reason, by **1.7–2.0×**
measured as join cost minus R\*Tree cost within a single store. That is the only
cross-store query figure worth quoting: the three were read in write order and
differ in page-cache warmth by up to 7× on an R\*Tree table that is
byte-identical in all of them.

**Sorting each batch by anchor before insert is not a cheaper partial measure
and should not be attempted.** It measured 18% *slower* than not sorting — ten
thousand keys sorted within a batch spanning the whole 64-bit space still land
on ten thousand different pages, so the sort buys no locality and costs its own
time. Recorded because an earlier version of this section proposed it.

**The one price is the point lookup, and it is affordable.** `get(ObjectId)`
resolves through the index and then the table, paying one extra B-tree descent:
**11.3 µs against 5.1 µs**, stable across repeated runs and therefore structural
rather than cache. Six microseconds on an incidental path buys fifteen minutes
on the bulk one. The first attempt to measure this found no difference and was
wrong — it probed synthetic anchors, hit 31 of 20,000, and so timed the miss
path, where the extra hop never runs.

Every figure above comes from a DRAM-less consumer SATA SSD near capacity
rather than UR-EXE-8's reference NVMe. They are a floor, and the ratios travel
better than the absolutes.

**The annotation pass has since been measured, and it is cheap when it is
ordered.** Ten million label assertions cost 56 seconds in ascending object
order against the object pass's 10.8 minutes, so the earlier reading of this
section — that the two passes would consume 21.6 of UR-EXE-8's 30 minutes and
leave about 8 for everything else — was wrong. Ordered, the second pass is a
rounding error on the first. It becomes 23 minutes, and the budget fails, only
when the annotations arrive in random object order. The schema findings are in
3.7.

**Store size at the reference object count**, measured rather than estimated:
3.0 GB of objects and R\*Tree, 137 MB for one label assertion per object, and
778 MB for three interned measurement assertions per object — about **3.9 GB
per slide** before rasters. No requirement bounds that; the absence of a disk
budget anywhere, against UR-EXE-2's memory ceiling, remains an open action.

The realistic write order — tiles completed out of sequence, objects contiguous
within a tile — has since been measured at **36.6 seconds**, which is the
ascending case rather than the shuffled one. The budget holds with room.

**Geometry encoding.** Open question 5 in `requirements.md` — how geometry is encoded, WKB versus a
compact custom encoding versus simplified contours — is **closed: a compact
delta-varint encoding**, lossless, with no simplification. It affects no
signature here. Each object's geometry is one BLOB, private to the store and
covered by the format version:

- Byte 0 is the encoding version, `1`. Then a varint ring count, then for each
  ring a varint `(pointCount << 1) | isHole` followed by its points.
- A ring's first point is stored as zigzag-varint absolute `x` and `y`. Each
  later point is stored as zigzag-varint deltas from the previous point,
  computed in wrapping `uint64_t` arithmetic, so every `int64_t` pair
  round-trips exactly.
- Varints are unsigned LEB128 of at most 10 bytes.

A contour traced at unit steps — the common case for segmentation output —
costs about two bytes per point rather than WKB's sixteen. A blob that is
truncated, has trailing bytes, an unknown version, an over-long varint, a ring
of fewer than 3 points, or a ring `Polygon::addRing` refuses throws
`InternalError` naming the object: a stored blob that `core` refuses is
corruption, not caller error.

Open question 4 — whether SQLite with R\*Tree sustains the reference object
count — is **closed yes**, conditional on the physical-key scheme above. The
spike measured query cost scaling with result size rather than store size,
realistic viewer viewports at 2 to 39 ms including geometry, and UR-OBS-1
holding exactly: 69,477 queries from a second process during an active
ten-million-object write, zero errors, no measurable writer slowdown. The event
journal and the concurrent-reader guarantee rest on the same SQLite instance
and are covered by the same result.

## 3.13 Aggregate queries — `storage/aggregate_query.hpp`

```cpp
enum class Statistic : int32_t { Count, Sum, Mean, StdDev, Min, Max, Percentile,
                                 Histogram, Density, AreaFraction };
enum class GroupBy : int32_t { None, ProducerLabel, LabelsOfStage, Parent, RegionsOf };

class AggregateQuery {                 // setters return *this
public:
    AggregateQuery& selection(const ObjectQuery& query);      // required
    AggregateQuery& measurement(const char* name);
    AggregateQuery& statistic(Statistic statistic);
    AggregateQuery& percentile(double p);                     // repeatable
    AggregateQuery& histogram(const double* edges, int32_t count);
    AggregateQuery& groupByProducerLabel();
    AggregateQuery& groupByLabelsOf(StageId stage);
    AggregateQuery& groupByParent();
    AggregateQuery& groupByRegionsOf(LayerId layer, const ObjectQuery& regions = ObjectQuery());
    AggregateQuery& includeUngrouped(bool include);           // default true
    AggregateQuery& pixelSizeMicrometres(double size);
    AggregateQuery& assertedBy(StageId stage);                // invalid id: none
    void validate() const;             // and one accessor per setting
};

class AggregateGroup {
public:
    GroupBy kind() const noexcept;
    LabelId label() const noexcept;    // ProducerLabel, LabelsOfStage
    const char* labelName() const noexcept;
    ObjectId object() const noexcept;  // Parent, RegionsOf
    int64_t count() const noexcept;
    int64_t measured() const noexcept;
    double sum() const noexcept;       // and mean, stdDev, min, max
    int32_t percentileCount() const noexcept;
    double percentileAt(int32_t index) const;
    int32_t binCount() const noexcept;
    int64_t binAt(int32_t index) const;
    int64_t belowFirstEdge() const noexcept;
    int64_t aboveLastEdge() const noexcept;
    double areaSquareMicrometres() const noexcept;
    double densityPerSquareMillimetre() const noexcept;
    double areaFraction() const noexcept;
};

class AggregateResult {
public:
    int32_t groupCount() const noexcept;
    const AggregateGroup& groupAt(int32_t index) const;
    int32_t toJson(char* buffer, int32_t capacity) const;
};

AggregateResult aggregate(Store& store, const AggregateQuery& query,
                          const CancellationToken& token = CancellationToken());
```

**Thread-safety:** `AggregateQuery` is ThreadConfined, the two result classes are
ThreadCompatible, and `aggregate` may be called from any thread.
**Requirements:** UR-RES-22.

**The JSON form.** `toJson` writes one object, UTF-8, without insignificant
whitespace, under the length and truncation contract of `OperationParameters::toJson`.
Below, a `RegionsOf` query with a pixel size of 1 asked for the mean, the median, a
histogram and the density; line breaks and comments are added here.

```jsonc
{"measurement":"score",               // left out when none was named
 "assertedBy":7,                      // the stage id; only when assertedBy was set
 "groupBy":"RegionsOf",               // the GroupBy name
 "statistics":["Count","Mean","Percentile","Histogram","Density"],  // in enum order
 "areaUnit":"um2","densityUnit":"per_mm2",  // only when the query had a pixel size
 "groups":[
  {"key":{"object":{"layer":3,"anchor":[20,20]}},  // a region or a parent
   "count":4,"measured":4,"mean":0.5,
   "percentiles":[{"p":50.0,"value":0.5}],         // in the order asked for
   "histogram":{"edges":[0.25,0.55,0.85],"counts":[3,1],"below":0,"above":0},
   "areaSquareMicrometres":2500.0,"densityPerSquareMillimetre":1600.0},
  {"key":null,                        // the objects in no region, and the one group of None
   "count":1,"measured":1,"mean":0.9,
   "percentiles":[{"p":50.0,"value":0.9}],
   "histogram":{"edges":[0.25,0.55,0.85],"counts":[0,0],"below":0,"above":1}}]}
```

A label group's key is `{"label":"<name>"}`. A group's members come in this order:
`key`, `count`, `measured`, `sum`, `mean`, `stdDev`, `min`, `max`, `percentiles`,
`histogram`, `areaSquareMicrometres`, `densityPerSquareMillimetre`, `areaFraction`.
All but the first three appear only when asked for; the area appears with `Density` or
`AreaFraction`. A value that is NaN or infinite is left out, since JSON has neither,
and `percentiles` is left out whole when nothing is measured. Numbers keep full double
precision.

**The value of an object** is its producer's measurement of that name when it has
one. Otherwise it is the value asserted by the *visible* stage that completed most
recently, the larger stage id deciding a tie. Visible means as in the selection's
`visibility()`: under `CompletedOnly` a `Complete` stage, under `IncludeInFlight`
any stage. An object with no such value counts in `count()` and not in `measured()`.
An unknown measurement name is therefore no error: `measured()` is 0 everywhere.
Under `IncludeInFlight` a `Running` stage ranks before every other, since the observer
opted into its work and a restart cleared what it asserted before, so a running
classifier's value supersedes the completed one it replaces (ties by the larger id);
the rest rank by completion time, a stage that never completed holding 0.
With `assertedBy(stage)` the value is instead the one `stage` asserted under the
measurement name, the producer's measurement ignored; the stage must be visible, or
the object is unmeasured. `validate` refuses `assertedBy` without a measurement, and
`aggregate` a stage that is not declared.

**Formulas**, in double, over the `n = measured()` values of a group:

- Mean: `sum / n`. Standard deviation: `sqrt(M2 / n)`, the population deviation, with
  `M2` the sum of squared deviations kept by Welford's update (`delta = v - mean; mean +=
  delta / k; M2 += delta * (v - mean)` for the k-th value, taken from the group's first
  value as origin, since the values arrive sorted and a one-sided rounding would
  accumulate), so a small spread around a large mean is not lost to cancellation. It is
  NaN when the mean or the variance is not finite, that is with an infinite value or an
  overflow of the sum or of the squared deviations.
- Percentile: nearest rank, `sorted[ceil(p × n / 100) - 1]`; `p = 0` gives the
  minimum. A `p × n / 100` within 4 ulps of a whole number is that number: rounding
  could otherwise lift a whole rank to the next one, as with `p = 16.1` and
  `n = 1000`.
- Histogram: bin `i` counts `edges[i] <= v < edges[i + 1]`. `belowFirstEdge()` counts
  `v < edges[0]`, and `aboveLastEdge()` counts `v >= edges[last]`.
- With `n = 0` the sum is 0, every bin is 0 and every other statistic is NaN.

Sum, mean, deviation, minimum, maximum, area, density and area fraction are filled in
whether asked for or not.

**Areas.** The area of a group is `Polygon::area()` in level-0 square pixels, holes
subtracted: the region's under `RegionsOf`; otherwise, for every group, that of the
selection's `withinPolygon` polygon when it has one. A group without an area, such as
the objects in no region, has NaN for all three figures. Stored measurements of a
region are not consulted, so an imported region needs none.

- `areaSquareMicrometres = area × pixelSize²`, NaN without a pixel size.
- `densityPerSquareMillimetre = count / (areaSquareMicrometres / 1e6)`.
- `areaFraction = Σ object area / area`, which needs no pixel size. An object's area is
  its producer's `area` measurement in square pixels; an object without one adds 0. The
  fraction is NaN when the group has objects but none carries that measurement, and 0
  when it has no objects.

**Groups.** They are ordered by key: ascending label id, or the parent's `ObjectId`.
Objects without a key form one group, last, whose `label()` and `object()` are
invalid; `includeUngrouped(false)` leaves it out.

- `None` always gives exactly one group, also for an empty selection. The other
  groupings give no group for one.
- `ProducerLabel` keys by the label on the object row.
- `LabelsOfStage` keys by each label the stage asserted, so an object with two labels
  counts in both groups. The labels of a stage that is not visible group nothing.
- `Parent` keys by the visible parent edge. As for `attachment()`, the edge alone
  decides, not the parent's own visibility.
- `RegionsOf` keys by each region whose outline holds the object's anchor pixel, by
  `region.contains(geometry.anchor())`. Nested regions each count an object, and an
  anchor on an edge two regions share belongs to one of them. Every region gives a
  group, also one that holds no object, `includeUngrouped(false)` or not.

`labelName()` is copied from the vocabulary when the aggregate runs.

**SQL shape.** One statement per query, spelled by `detail::buildAggregate` around the
`FROM` and `WHERE` that `buildObjectQuery` makes for the selection:

```sql
SELECT o.rowid, o.layer_id, o.anchor_id,
       <key> AS group_key, <parent anchor or NULL> AS group_anchor,
       COALESCE(<producer's value>, <latest visible assertion>) AS group_value,
       <producer's area in square pixels> AS object_area
       [, o.geometry]                       -- only with a selection polygon
FROM <selection> [LEFT JOIN <label_assertions or parent_edges>]
WHERE <selection>
ORDER BY group_key IS NULL, group_key, group_anchor, group_value, o.layer_id, o.anchor_id
```

The rows are reduced in one pass in C++. Values arrive sorted, so a percentile indexes
into them; they are buffered, one group at a time, only when percentiles are asked for.
The object id ends the ordering so that sums do not depend on the order of arrival
(UR-QA-3). A selection polygon is tested exactly in C++, with the cursor's predicate.
The statement and the stage check read one snapshot.

**The region loop.** The regions are the objects of the `RegionsOf` layer that the
`regions` query selects, read with the selection's visibility (the `regions` query's
own is overridden) through the cursor of `ObjectStore::query`, in `ObjectId` order.
For each one the statement above runs with the selection's polygon set to the region
under `SpatialPredicate::AnchorInside`, so the R*Tree narrows the rows and membership
is the cursor's own predicate. The objects in no region need one more run, of the
plain selection, that skips the rowids the regions claimed. That set holds one entry
per object in a region; `includeUngrouped(false)` saves both the set and the run. All
these runs read one snapshot. The regions come from the cursor's own snapshot, taken
just before: a commit between the two can change the objects but not the regions.

**Refusals** are `InvalidArgumentError`. `validate()`, which `aggregate` calls first,
starts its text `AggregateQuery: ` and refuses what is wrong without a store. Against
the store the text starts `aggregate: `, as in `aggregate: stage 99 is not declared`
for `LabelsOfStage` and `aggregate: layer 7 is not semantic` for a `RegionsOf` layer that
is primitive or unknown. A value outside its enumeration in the selection or in the
`regions` query is refused the same way, as in
`aggregate: label filter 7 is not a LabelFilter`. A closed store throws `IoError`.

**Time.** The budget is one million objects summarised in under 20 s: the mean, the
median and a histogram of one measurement, in one group, in a Release build. Measured
once, on 2026-12-28, on a development machine under Windows:

| Selection | Time |
|---|---|
| a layer | 1.95 s |
| the same with a `withinPolygon` polygon covering every object | 4.04 s |

The second takes longer because the geometry is read, sorted and tested too. The test
that checks the budget, on the first selection, and prints both times is disabled by
default. To run it:

```
build/bin/Release/slideio_processor_storage_tests.exe --gtest_also_run_disabled_tests --gtest_filter=AggregateTest.DISABLED_MillionObjectsSummarisedWithinBudget
```

**Cancellation.** The token is checked before the store is read, every 4096 rows and
after each region, and throws `CancelledError`; nothing partial is returned. SQLite
sorts before it yields the first row, and that sort is not interrupted.

**Test seam.** `detail::setAggregateRegionHookForTesting(hook, state)` sets a function
called after each region is reduced and before the token is checked, so a test can cancel
between two regions. It exists only in a build with test seams (SDS 00 C-15).
