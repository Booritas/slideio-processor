# SDS — Class diagrams

**Status:** draft for review
**Date:** 2026-10-08
**Parent:** [SDS README](README.md)

The classes of all nine modules, drawn. Nothing here is new: every class,
member and relationship comes from [01](01-core.md)–[07](07-reporting.md) and
[09](09-run.md), and
where a drawing and a module document disagree, **the module document is
correct**. This exists to make the shape visible before the detail — which
classes there are, which own which, and which of them cross a module boundary.

---

## Notation

| In the drawings | Means |
|---|---|
| `<<ThreadSafe>>`, `<<Immutable>>`, `<<ThreadCompatible>>`, `<<ThreadConfined>>` | the class's C-7 thread-safety level, which every public class carries exactly one of |
| `<<interface>>` | abstract base with pure virtuals; the level follows it where the module states one |
| `<<enumeration>>`, `<<POD>>`, `<<free functions>>` | an `enum class : int32_t` (C-2), a plain struct exempt from pimpl, a header of non-member functions |
| `cstr`, `voidptr`, `bytes` | `const char*` (UTF-8, with C-4's lifetime rules), `void*` and `uint8_t*`. Written as aliases because a Mermaid member line ending in `*` has the star eaten as its abstract-method marker |
| `◆──` filled diamond | composition: the owner's lifetime governs |
| `◇──` open diamond | aggregation: shared or borrowed, typically a `shared_ptr` or a reference to a parent-owned sub-object |
| `··>` dashed | depends on, calls, or returns |
| `──▷` hollow triangle | realizes an interface |

Members are the defining ones, not all of them. Parameter lists are shortened
where the module document gives them in full. Overloads appear once.

**What the drawings deliberately omit:** constructors, destructors, copy and
move members, `count()`/`at()` accessor pairs where they are the C-5 collection
convention rather than anything structural, and every `Ptr` alias (`StorePtr`,
`CursorPtr`, …), which C-2 declares next to each handle type.

---

## D.1 The nine modules

```mermaid
flowchart TB
    subgraph engine["slideio-processor-engine — links OpenCV"]
        workspace["workspace<br/>stages, re-run, staleness"]
        algorithm["algorithm<br/>the catalog — a leaf"]
        pipeline["pipeline<br/>tiling, halo, budget, threads"]
        masks["masks<br/>label-mask scenes, MaskWriter"]
        run["run<br/>pipeline file, SlideRun"]
    end
    subgraph data["slideio-processor-data — links no OpenCV"]
        reporting["reporting<br/>CSV, Parquet, GeoJSON, raster TIFF"]
        storage["storage<br/>the store file"]
        config["config<br/>settings, vocabulary, backend"]
        core["core<br/>types and interfaces"]
    end

    config --> core
    storage --> core
    storage --> config
    reporting --> core
    reporting --> config
    reporting --> storage
    pipeline --> core
    pipeline --> config
    pipeline -->|ObjectView only| storage
    algorithm --> core
    algorithm --> config
    algorithm --> pipeline
    workspace --> core
    workspace --> config
    workspace --> pipeline
    workspace --> storage
    workspace --> masks
    workspace --> reporting
    masks --> core
    masks --> config
    masks --> storage
    masks --> reporting
    run --> core
    run --> config
    run --> pipeline
    run --> storage
    run --> reporting
    run --> workspace
    run --> masks
```

`workspace` reaches `masks` for one function, `makeSceneRasterSource` (D.8.1),
which reads an imported label mask as a raster (`04-workspace.md` 4.4). `masks`
does not depend on `workspace`, so there is no cycle.

`workspace` reaches `reporting` for the scores of `07-reporting.md` 7.7a:
`Workspace::scoreSummary` returns a `ScoreSummary`, and the rule `object.score`
shares the summary's arithmetic. `reporting` depends on `core`, `config` and
`storage` only, so there is no cycle here either.

`run` (D.10, SDS 09) sits on top: it drives `workspace`, `masks` and
`reporting` for a whole slide and, like `workspace`, reaches `algorithm` only by
name through the catalog.

`storage` reads and writes rasters with **libtiff**, linked privately into the data
library and never SlideIO or OpenCV: a persisted raster is a pyramidal TIFF beside
the store (`03-storage.md` 3.8), and the SlideIO libraries embed OpenCV statically,
which design 5.1 keeps out of the viewer's data library. The files are standard
tiled BigTIFFs that SlideIO is expected to open (not yet tested; `03-storage.md`
3.8). The alternative home was
`reporting`, but persistence with attribution and discard is `storage`'s subject,
while `reporting` exports finished results.

An arrow is *depends on*. Three absences carry the design:

- **`algorithm` is a leaf** — no arrow points at it. The one use left out of the
  diagram is internal: `workspace`'s built-in object rules read their parameters
  through `algorithm`'s reader, and `object.neighbours` and `object.relate` also use
  its `detail::centroidOf` (`06-algorithm.md` 6.11). `workspace` resolves
  operations by name through `pipeline::OperationCatalog`, so the catalog's
  contents can change without touching anything above it (design 4), which is
  what let the v1 catalog be settled last and what keeps v1.1 additions free
  (`06-algorithm.md` 6.10).
- **`algorithm` never reaches `storage`.** An operation emits into
  `core::ObjectSink` and never sees a database, so transaction and batching
  discipline exists in one implementation no algorithm author can bypass.
- **A pipeline run never reaches `storage`** either, which is why
  `restrictToLayer` cannot live on `PipelineSpec` — resolving a layer to a
  region needs a store. The module's one arrow to `storage` is `ObjectView`
  (D.6.1), which an object rule reads asserted measurements through; no
  operation and no run uses it.

The boxed split is the library split: a viewer links the lower box and loads no
OpenCV.

---

## D.2 `core`

Four drawings: values, errors, the flow interfaces, and the services. `core`
holds no state and performs no I/O beyond the GeoJSON codec.

### D.2.1 Values and identity

```mermaid
classDiagram
    direction TB

    class DataType {
        <<enumeration>>
        Byte, Int8, UInt16, Int16
        UInt32, Int32, UInt64, Int64
        Float16, Float32, Float64
        Unknown
    }

    class DataTypeSet {
        <<ThreadCompatible>>
        +all() DataTypeSet
        +add(DataType) DataTypeSet
        +contains(DataType) bool
        +intersect(DataTypeSet) DataTypeSet
        +bits() uint32_t
    }

    class Point64 {
        <<POD>>
        +int64_t x
        +int64_t y
    }

    class Rect64 {
        <<POD>>
        +int64_t x, y, width, height
        +area() int64_t
        +intersects(Rect64) bool
        +intersected(Rect64) Rect64
        +united(Rect64) Rect64
    }

    class Polygon {
        <<ThreadCompatible>>
        +ringCount() int32_t
        +ringIsHole(int32_t) bool
        +ringPoints(int32_t, Point64* buf, int64_t cap) int64_t
        +addRing(const Point64* pts, int64_t n, bool hole) void
        +boundingBox() Rect64
        +anchor() Point64
        +area() double
        +centroid() Point64
    }

    class LayerId {
        <<Immutable>>
        +value() int32_t
        +isValid() bool
    }

    class StageId {
        <<Immutable>>
        +value() int32_t
    }

    class LabelId {
        <<Immutable>>
        +value() int32_t
    }

    class ObjectId {
        <<Immutable>>
        +fromAnchor(LayerId, Point64) ObjectId
        +layer() LayerId
        +anchorPacked() int64_t
        +anchorPoint() Point64
        +toString(char* buf, int32_t cap) int32_t
    }

    class Measurement {
        <<ThreadCompatible>>
        +name() cstr
        +value() double
        +unit() MeasurementUnit
        +isCalibrated() bool
    }

    class MeasurementSet {
        <<ThreadCompatible>>
        +set(cstr name, double, MeasurementUnit) void
        +find(cstr name, Measurement& out) bool
        +remove(cstr name) void
    }

    class ObjectRecord {
        <<ThreadCompatible>>
        +id() ObjectId
        +layer() LayerId
        +stage() StageId
        +geometry() Polygon
        +boundingBox() Rect64
        +hasLabel() bool
        +label() LabelId
        +measurements() MeasurementSet
        +setGeometry(Polygon) void
        +setLayer(LayerId) void
        +setLabel(LabelId) void
    }

    class ChannelSelection {
        <<ThreadCompatible>>
        +all() ChannelSelection
        +single(int32_t) ChannelSelection
        +range(int32_t first, int32_t n) ChannelSelection
        +isAll() bool
        +contains(int32_t) bool
    }

    class BlockPlane {
        <<POD>>
        +voidptr data
        +DataType type
        +int64_t rowStrideBytes
        +int32_t sourceChannel
    }

    class BlockView {
        <<ThreadCompatible>>
        +BlockView(int64_t w, int64_t h, Rect64 slideRect, int32_t level, const BlockPlane* planes, int32_t n)
        +isNull() bool
        +width() int64_t
        +height() int64_t
        +slideRect() Rect64
        +level() int32_t
        +planeCount() int32_t
        +planeData(int32_t) voidptr
        +planeType(int32_t) DataType
        +planeRowStrideBytes(int32_t) int64_t
        +planeSourceChannel(int32_t) int32_t
    }

    ObjectRecord *-- Polygon : geometry
    ObjectRecord *-- MeasurementSet : measurements
    ObjectRecord ..> ObjectId : id() is derived, never stored
    MeasurementSet *-- Measurement
    ObjectId *-- LayerId : composite key
    ObjectId ..> Point64 : fromAnchor
    Polygon ..> Point64 : rings of
    Polygon ..> Rect64 : boundingBox
    DataTypeSet ..> DataType
    BlockView ..> BlockPlane : constructed from, caller-owned memory
    BlockView ..> DataType : one per plane
    Rect64 ..> Point64 : contains
```

Two relationships here decide more than they look like they do.

`ObjectRecord ··> ObjectId` is dashed because `id()` is **computed**, not held:
it is `ObjectId::fromAnchor(layer(), geometry().anchor())`, so setting the
geometry changes the identifier. That is the whole of decision 8 — identity is
position — and it is what makes results byte-identical across worker counts and
tile sizes (UR-QA-3). `Polygon::anchor()` is therefore part of the store
format's stability contract, not an implementation detail.

`ObjectRecord` has no `setStage` and no parent accessor, and both absences are
load-bearing: the stage is stamped by the writer that emits the record
(`03-storage.md` 3.5), and the parent is a separate edge record so an object can
be attached after it was written (UR-RES-4).

`BlockView` is planar — one plane per selected channel, each with its own
`DataType` — which is what lets a scene mixing `Byte` and `Float32` be
processed without special-casing (UR-IMG-9), and what gives NumPy a zero-copy
view (UR-API-3). `width()` is in level pixels while `slideRect()` is in level-0
coordinates; the two disagree by the level's scale whenever `level() > 0`, by
design.

### D.2.2 The error hierarchy

```mermaid
classDiagram
    direction TB

    class ErrorCode {
        <<enumeration>>
        InvalidArgument, UnsupportedDataType
        ChannelArity, StoreFormat
        Stage, Tile, Cancelled, Io, Internal
    }

    class ProcessorError {
        <<Immutable>>
        +what() cstr
        +code() ErrorCode
        +stageName() cstr
        +operationName() cstr
        +cause() cstr
        +hasTile() bool
        +tileX() int64_t
        +tileY() int64_t
    }

    class UnsupportedDataTypeError {
        +offendingType() DataType
        +supportedTypes() DataTypeSet
    }

    class ChannelArityError {
        +offendingChannelCount() int32_t
    }

    class StoreFormatError {
        +storeVersion() int32_t
        +libraryVersion() int32_t
    }

    class InvalidArgumentError
    class StageError
    class TileError
    class CancelledError
    class IoError
    class InternalError

    ProcessorError <|-- InvalidArgumentError
    ProcessorError <|-- UnsupportedDataTypeError
    ProcessorError <|-- ChannelArityError
    ProcessorError <|-- StoreFormatError
    ProcessorError <|-- StageError
    ProcessorError <|-- TileError
    ProcessorError <|-- CancelledError
    ProcessorError <|-- IoError
    ProcessorError <|-- InternalError
    ProcessorError ..> ErrorCode
```

**The hierarchy is closed.** UR-API-5 requires that nothing else escape a
public boundary, so every module catches SQLite, OpenCV and standard-library
exceptions and rethrows them as one of these with the original message kept as
`cause()`. The context accessors are UR-EXE-5: a failure names the stage, the
operation and the tile, and fields that do not apply read empty rather than
being absent.

### D.2.3 Flow interfaces — the reason `algorithm` never links `storage`

```mermaid
classDiagram
    direction TB

    class ObjectSink {
        <<interface>>
        +emit(ObjectRecord) void
        +emitKept(ObjectRecord) bool
        +emitOwned(ObjectRecord) bool
        +emitTagged(ObjectRecord, int64_t provenance, int64_t joinKey) bool
        +flush() void
        +emittedCount() int64_t
    }

    class EdgeSink {
        <<interface>>
        +assertParent(ObjectId child, ObjectId parent) void
        +assertDerivedFrom(ObjectId derived, ObjectId primitive) void
        +flush() void
        +assertedCount() int64_t
    }

    class RasterSink {
        <<interface, ThreadSafe>>
        +writeTile(BlockView) void
        +flush() void
        +tilesWritten() int64_t
    }

    class AnnotationSink {
        <<interface>>
        +assertLabel(ObjectId, LabelId) void
        +assertMeasurement(ObjectId, cstr name, double, MeasurementUnit) void
        +flush() void
        +assertedCount() int64_t
    }

    class Cursor {
        <<interface, ThreadConfined>>
        +next() bool
        +current() ObjectRecord
        +position() int64_t
        +close() void
    }

    class ObjectSource {
        <<interface>>
        +query(ObjectQuery) CursorPtr
        +count(ObjectQuery) int64_t
        +get(ObjectId, ObjectRecord& out) bool
    }

    class TileMaskSource {
        <<interface, ThreadSafe>>
        +fillMask(RasterMask out) void
    }

    class TileRasterSource {
        <<interface, ThreadSafe>>
        +fillTile(BlockView out) void
        +planeType() DataType
        +planeCount() int32_t
    }

    class RasterMask {
        <<ThreadCompatible>>
    }

    class ObjectQuery {
        <<ThreadConfined>>
        +layer(LayerId) ObjectQuery
        +stage(StageId) ObjectQuery
        +intersecting(Rect64) ObjectQuery
        +withinPolygon(Polygon, SpatialPredicate) ObjectQuery
        +label(LabelId) ObjectQuery
        +attachment(AttachmentFilter) ObjectQuery
        +measurementAtLeast(cstr, double) ObjectQuery
        +visibility(StageVisibility) ObjectQuery
        +limit(int64_t) ObjectQuery
        +isUnfiltered() bool
    }

    class StageVisibility {
        <<enumeration>>
        CompletedOnly
        IncludeInFlight
    }

    class ObjectRecord {
        <<ThreadCompatible>>
    }

    ObjectSink ..> ObjectRecord : emits
    AnnotationSink ..> ObjectRecord : asserts about, never modifies
    Cursor ..> ObjectRecord : current()
    ObjectSource ..> Cursor : returns
    ObjectSource ..> ObjectQuery : takes
    ObjectQuery ..> StageVisibility : default CompletedOnly
    TileMaskSource ..> RasterMask : fills
    TileMaskSource ..> ObjectSource : makeLayerMaskSource queries
    TileRasterSource ..> ObjectSource : makeLayerRasterSource queries
```

Eight interfaces and one query. `storage` provides implementations of five of
them (D.9); `algorithm` consumes three and links neither SQLite nor `storage`.

`TileRasterSource` is `TileMaskSource` with a value instead of a bit: the
coarse half of a multi-resolution pair, read one tile at a time. Its default
implementation is in `core` for the same reason — it needs an `ObjectSource`,
an `ObjectQuery` and the rasteriser and nothing else.

`AnnotationSink` is shaped after `EdgeSink`, not after `ObjectSink`, and the
resemblance is the design: both assert something *about* an object that
already exists, neither creates or mutates one, and both are undone by
deleting what one stage claimed. That is why a later classification stage needs
no new kind of component — it is an ordinary operation that happens to write
through a different sink (`03-storage.md` 3.7).

`TileMaskSource` is the one whose default implementation *is* in `core`:
`makeLayerMaskSource` needs an `ObjectSource`, an `ObjectQuery` and the
rasteriser, all of which are `core`, so putting it anywhere else would export
a dependency to no purpose. It resolves a restriction one tile at a time,
which is what keeps a restriction to a ten-million-object layer inside the
memory ceiling (`01-core.md` 1.17).

`ObjectQuery` is declared here rather than in `storage` for exactly that
reason: a stage must be able to query earlier stages' objects through
`ObjectSource` (UR-STG-3) without linking the store. Neither sink names a
stage — attribution belongs to the writer behind the interface, so an operation
cannot misattribute what it emits and does not have to know it could.

`visibility()` defaulting to `CompletedOnly` is what makes UR-STG-5 hold by
query filter rather than by rollback: a later stage never sees another's
partial output. An observer opts into `IncludeInFlight` and accepts retraction
(UR-OBS-4).

There is no method anywhere that materialises a result set. UR-RES-6 permits
that only as an explicit, filter-bounded call, and it lives in `reporting`
(D.8).

### D.2.4 Services

```mermaid
classDiagram
    direction TB

    class MemoryBudget {
        <<interface, ThreadSafe>>
        +ceilingBytes() int64_t
        +availableBytes() int64_t
        +tryReserve(int64_t) bool
        +reserveOrWait(int64_t, CancellationToken) void
        +release(int64_t) void
    }

    class CancellationSource {
        <<ThreadSafe>>
        +token() CancellationToken
        +cancel() void
        +isCancelled() bool
    }

    class CancellationToken {
        <<ThreadCompatible>>
        +isCancelled() bool
        +throwIfCancelled() void
    }

    class ProgressObserver {
        <<interface>>
        +onProgress(cstr stage, double frac, int64_t done, int64_t total) void
    }

    class LogSink {
        <<interface, implementations must be thread-safe>>
        +write(LogLevel, cstr message) void
    }

    class Provenance {
        <<ThreadCompatible>>
        +slideId() cstr
        +sceneIndex() int32_t
        +libraryVersion() cstr
        +createdAtUnixMs() int64_t
        +toJson(char* buf, int32_t cap) int32_t
    }

    class GeoJsonReader {
        <<ThreadConfined>>
        +next() bool
        +geometry() Polygon
        +classification() cstr
        +layerName() cstr
        +featuresRead() int64_t
        +featureIndex() int64_t
        +setWarningsEnabled(bool) void
    }

    class GeoJsonWriter {
        <<ThreadConfined>>
        +begin(Provenance) void
        +writeFeature(ObjectRecord, cstr layer, cstr[] labels, bool[] isLocal, int32_t n) void
        +writeFeature(ObjectRecord, cstr layer, cstr[] labels, bool[] isLocal, int32_t n, ObjectId* parent) void
        +end() void
        +featuresWritten() int64_t
    }

    class coreFunctions {
        <<free functions>>
        +makeMemoryBudget(int64_t) MemoryBudgetPtr
        +setLogSink(LogSinkPtr) void
        +exchangeLogSink(LogSinkPtr) LogSinkPtr
        +setLogLevel(LogLevel) void
        +logMessage(LogLevel, cstr fmt) void
        +libraryVersion() cstr
        +rasteriseInto(RasterMask, Polygon) void
        +dilateMask(RasterMask, int32_t radius) void
        +makeLayerMaskSource(ObjectSource, LayerId, double) TileMaskSourcePtr
        +makeLayerRasterSource(ObjectSource, LayerId, LayerRasterContent) TileRasterSourcePtr
        +makeFilteredObjectSource(ObjectSource, ObjectQuery) shared_ptr~ObjectSource~
    }

    class RasterMask {
        <<ThreadCompatible>>
        +RasterMask(Rect64 regionAtLevel, int32_t level, double levelScale)
        +regionAtLevel() Rect64
        +level() int32_t
        +levelScale() double
        +row(int64_t y) bytes
        +test(Point64 levelPoint) bool
        +testLevel0(Point64 slidePoint) bool
        +isEmpty() bool
        +setPixelCount() int64_t
    }

    CancellationSource ..> CancellationToken : hands out
    MemoryBudget ..> CancellationToken : reserveOrWait
    GeoJsonWriter ..> Provenance : begin()
    GeoJsonReader ..> Polygon
    GeoJsonWriter ..> ObjectRecord
    coreFunctions ..> MemoryBudget : factory
    coreFunctions ..> LogSink : installs
    coreFunctions ..> RasterMask : fills
    RasterMask ..> Polygon : rasterised from
    RasterMask ..> Rect64
```

`MemoryBudget` is declared in `core` and nowhere else because UR-EXE-2's
ceiling has to cover raster tiles, object accumulation *and* store buffers
together, while a pipeline run does not use `storage`. `workspace`
constructs one instance and hands the same one to both (D.5) — the only
arrangement under which a single ceiling spans both.

One GeoJSON codec, used from both ends by different modules: `storage` holds
the reader for import, `reporting` the writer for export. That placement is why
splitting import from export across two modules does not mean two parsers.
---

## D.3 `config`

```mermaid
classDiagram
    direction TB

    class Configuration {
        <<Immutable>>
        +defaults() Configuration
        +processDefault() Configuration
        +setProcessDefault(Configuration) void
        +memoryCeilingBytes() int64_t
        +workerCount() int32_t
        +tileWidth() int32_t
        +tileHeight() int32_t
        +tileSizeFromSlide() bool
        +logFilePath() cstr
        +logLevel() LogLevel
        +eventPollIntervalMs() int32_t
        +eventSignalEnabled() bool
        +objectBatchSize() int64_t
        +scratchDirectory() cstr
        +equals(Configuration) bool
    }

    class ConfigurationBuilder {
        <<ThreadConfined>>
        +memoryCeilingBytes(int64_t) ConfigurationBuilder
        +workerCount(int32_t) ConfigurationBuilder
        +tileSize(int32_t w, int32_t h) ConfigurationBuilder
        +logLevel(LogLevel) ConfigurationBuilder
        +eventSignalEnabled(bool) ConfigurationBuilder
        +objectBatchSize(int64_t) ConfigurationBuilder
        +scratchDirectory(cstr) ConfigurationBuilder
        +build() Configuration
    }

    class StandardVocabulary {
        <<Immutable>>
        +instance() StandardVocabulary
        +version() int32_t
        +labelCount() int32_t
        +labelName(LabelId) cstr
        +findLabel(cstr, LabelId& out) bool
        +isStandard(LabelId) bool
        +conventionalLayer(LabelId) cstr
    }

    class BackendCapabilities {
        <<Immutable>>
        +instance() BackendCapabilities
        +backendName() cstr
        +backendVersion() cstr
        +supportedTypes() DataTypeSet
        +supports(DataType) bool
        +storageOnlyTypes() DataTypeSet
    }

    class configFunctions {
        <<free functions>>
        +configureLogging(Configuration) void
        +configureLogging(LogSinkPtr, LogLevel) void
        +standardVocabularyVersion() int32_t
    }

    ConfigurationBuilder ..> Configuration : build() validates all at once
    StandardVocabulary ..> LabelId
    BackendCapabilities ..> DataTypeSet
    configFunctions ..> Configuration : reads
    configFunctions ..> LogSink : installs behind core's facade
```

Two singletons and one value. `Configuration` is immutable and **captured by
copy** at construction by every `Workspace`, `Pipeline` and `Store`, so
`setProcessDefault` affects only objects made later — a worker count or tile
size changing mid-run would break UR-QA-3's determinism in a way that
reproduces only intermittently.

The builder/value split that `config` uses here is the one `PipelineSpec`
(D.6) deliberately does *not* use, and 05 §5.4 says why.

`BackendCapabilities::storageOnlyTypes()` is the concrete form of UR-IMG-10
versus UR-IMG-11: the library carries all eleven types losslessly whatever the
backend, and only an *algorithm* may decline one. Under OpenCV 4 the set holds
`UInt32`, `Int64` and `UInt64`; under OpenCV 5 it empties, with no API change.

---

## D.4 `storage`

The largest public surface in the library, and the module a viewer links
without OpenCV. Two drawings: what a `Store` is made of, and the paths that
write to it.

### D.4.1 `Store` and its registries

```mermaid
classDiagram
    direction TB

    class Store {
        <<ThreadSafe>>
        +open(cstr path, OpenMode, Configuration) StorePtr
        +path() cstr
        +formatVersion() int32_t
        +mode() OpenMode
        +isReadOnly() bool
        +layers() LayerRegistry
        +vocabulary() VocabularyRegistry
        +objects() ObjectStore
        +edges() EdgeStore
        +events() EventJournal
        +stageStates() StageStateReader
        +provenance() Provenance
        +pixelSizeOverrideMicrons(double ref) bool
        +setPixelSizeOverrideMicrons(double) void
        +clearPixelSizeOverride() void
        +close() void
    }

    class OpenMode {
        <<enumeration>>
        ReadOnly
        ReadWrite
        CreateNew
    }

    class LayerRegistry {
        <<ThreadSafe>>
        +declareSemantic(cstr name, LayerId parent) LayerId
        +declarePrimitive(cstr name) LayerId
        +pixelLayer() LayerId
        +name(LayerId) cstr
        +kind(LayerId) LayerKind
        +parent(LayerId) LayerId
        +isAbove(LayerId desc, LayerId anc) bool
        +isDropped(LayerId) bool
        +writerStageAt(LayerId, int32_t) StageId
        +coarsestAnalysisLevel(LayerId) int32_t
        +recordAnalysisLevel(LayerId, int32_t) void
    }

    class VocabularyRegistry {
        <<ThreadSafe>>
        +recordedStandardVersion() int32_t
        +addLocal(cstr name) LabelId
        +name(LabelId) cstr
        +origin(LabelId) LabelOrigin
        +isRecognised(LabelId) bool
        +importPolicy() ImportPolicy
        +setImportPolicy(ImportPolicy) void
    }

    class StageStateReader {
        <<ThreadSafe>>
        +find(cstr name, StageId& out) bool
        +name(StageId) cstr
        +status(StageId) StageStatus
        +isStale(StageId) bool
        +configuration(StageId) cstr
        +completedAtUnixMs(StageId) int64_t
        +staleSinceUnixMs(StageId) int64_t
        +outcome(StageId) cstr
        +counters(StageId) cstr
        +dependencyAt(StageId, int32_t) StageId
        +writtenLayerAt(StageId, int32_t) LayerId
    }

    class StageStateWriter {
        <<ThreadSafe>>
        +declare(cstr name, cstr configurationJson) StageId
        +setStatus(StageId, StageStatus) void
        +setStatus(StageId, StageStatus, cstr outcome) void
        +setCounters(StageId, cstr countersJson) void
        +setStale(StageId, bool) void
        +setConfiguration(StageId, cstr) void
        +addDependency(StageId, StageId) void
        +clearDependencies(StageId) void
        +addWrittenLayer(StageId, LayerId) void
        +revision() uint64_t
    }

    class StageStateWriter_Batch {
        <<NotThreadSafe>>
        +Batch(StageStateWriter&)
        +commit() void
    }

    class ObjectStore {
        <<ThreadSafe>>
    }
    class EdgeStore {
        <<ThreadSafe>>
    }
    class EventJournal {
        <<ThreadSafe>>
    }

    Store *-- LayerRegistry
    Store *-- VocabularyRegistry
    Store *-- ObjectStore
    Store *-- EdgeStore
    Store *-- EventJournal
    Store *-- StageStateReader
    Store *-- StageStateWriter
    StageStateWriter ..> StageStateWriter_Batch : nested class, one open per thread
    Store ..> OpenMode
    Store ..> Provenance : slide-level record
    LayerRegistry ..> LayerKind
    VocabularyRegistry ..> LabelOrigin
    StageStateReader ..> StageStatus
```

Every sub-object is **owned by the `Store` and handed out by reference**,
valid until `close()` (C-8). A `Store` is `ThreadSafe` throughout: WAL mode,
one mutex-guarded write connection and a pool of read connections (03 §3.2),
which is what lets a `ReadOnly` store in
a viewer process read while a `ReadWrite` store in a script process writes —
UR-OBS-1, measured in the [spike](../2026-10-07-spike-q3-q4-findings.md) §2.3.

`StageStateWriter::Batch` (03 §3.10a) is how `workspace` makes several stage
writes one transaction: the constructor takes the write lock, the thread's
writes join it as savepoints, and `commit()` publishes them all at once. It is
`NotThreadSafe` by design, one per thread.

`coarsestAnalysisLevel` is how a consumer learns **what a boundary is worth**.
Every polygon is in level-0 coordinates (UR-SEG-4), so a `tissue` layer
detected at level 4 stores integers whose true precision is ±16 level-0
pixels. It is the maximum over all writers, because a layer is only as precise
as its coarsest contributor, and it is what `StageRunner` reads to size its
mask dilation (D.5).

`isAbove` lives here rather than in `workspace` because the containment
ordering constrains edges the store must reject no matter who writes them —
including GeoJSON import and any future external tool.

### D.4.2 The write paths, the journal, and import

```mermaid
classDiagram
    direction TB

    class ObjectSink {
        <<interface>>
    }
    class ObjectSource {
        <<interface>>
    }
    class EdgeSink {
        <<interface>>
    }
    class AnnotationSink {
        <<interface>>
    }
    class Cursor {
        <<interface>>
    }

    class ObjectStore {
        <<ThreadSafe>>
        +writerForStage(StageId) ObjectWriterPtr
        +query(ObjectQuery) CursorPtr
        +count(ObjectQuery) int64_t
        +get(ObjectId, ObjectRecord& out) bool
        +discardStage(StageId) void
        +totalObjectCount() int64_t
        +objectCountInLayer(LayerId) int64_t
        +measurementNameCount() int32_t
        +measurementNameAt(int32_t) const char*
    }

    class ObjectWriter {
        <<ThreadSafe>>
        +emit(ObjectRecord) void
        +flush() void
        +emittedCount() int64_t
        +batchSizeObjects() int64_t
        +stage() StageId
    }

    class EdgeStore {
        <<ThreadSafe>>
        +writerForStage(StageId) EdgeWriterPtr
        +parentOf(ObjectId, ObjectId& out) bool
        +childrenOf(ObjectId) CursorPtr
        +isAttached(ObjectId) bool
        +originsOf(ObjectId) CursorPtr
        +derivedFrom(ObjectId) CursorPtr
        +discardEdgesOfStage(StageId) void
    }

    class RasterRegistry {
        <<ThreadSafe>>
        +declare(RasterDeclaration) RasterId
        +writerForStage(StageId, RasterId) RasterWriterPtr
        +sourceFor(RasterId) TileRasterSourcePtr
        +isPopulated(RasterId) bool
        +bytesOnDisk(RasterId) int64_t
        +discardRasterOfStage(StageId) void
    }

    class RasterWriter {
        <<ThreadSafe, flush exclusive>>
        +writeTile(BlockView) void
        +flush() void
        +raster() RasterId
        +stage() StageId
    }

    class AnnotationStore {
        <<ThreadSafe>>
        +writerForStage(StageId) AnnotationWriterPtr
        +labelCount(ObjectId) int32_t
        +labelAt(ObjectId, int32_t) LabelId
        +labelAssertedBy(ObjectId, int32_t) StageId
        +assertedMeasurementCount(ObjectId) int32_t
        +assertedMeasurementAt(ObjectId, int32_t) Measurement
        +assertedMeasurementColumnCount() int32_t
        +assertedMeasurementColumnAt(int32_t, StageId&, cstr&) void
        +discardAnnotationsOfStage(StageId) void
    }

    class AnnotationWriter {
        <<ThreadSafe, flush exclusive>>
        +assertLabel(ObjectId, LabelId) void
        +assertMeasurement(ObjectId, cstr, double, MeasurementUnit) void
        +flush() void
        +assertedCount() int64_t
        +stage() StageId
    }

    class EdgeWriter {
        <<ThreadSafe, flush exclusive>>
        +assertParent(ObjectId child, ObjectId parent) void
        +assertDerivedFrom(ObjectId, ObjectId) void
        +flush() void
        +stage() StageId
    }

    class EventJournal {
        <<ThreadSafe>>
        +kFromBeginning int64_t
        +kFromNow int64_t
        +oldestSequence() int64_t
        +newestSequence() int64_t
        +subscribe(int64_t fromSequence) EventCursorPtr
        +truncateBelow(int64_t) void
    }

    class EventCursor {
        <<interface, ThreadConfined>>
        +next(int32_t timeoutMs) bool
        +current() Event
        +position() int64_t
        +close() void
    }

    class Event {
        <<ThreadCompatible>>
        +sequence() int64_t
        +kind() EventKind
        +timestampUnixMs() int64_t
        +stage() StageId
        +layer() LayerId
        +objectCount() int64_t
        +boundingBox() Rect64
        +stageStatus() StageStatus
    }

    class GeoJsonImporter {
        <<ThreadConfined>>
        +GeoJsonImporter(Store, LayerId target, StageId asserting)
        +import(cstr path) ImportResult
        +import(cstr path, ProgressObserver*, CancellationToken) ImportResult
    }

    class GeoJsonReader {
        <<core module>>
    }

    class ImportResult {
        <<ThreadCompatible>>
        +objectsImported() int64_t
        +labelsRegistered() int32_t
        +featuresSkipped() int32_t
        +policyApplied() ImportPolicy
    }

    class AggregateQuery {
        <<ThreadConfined>>
        +selection(ObjectQuery) AggregateQuery
        +measurement(cstr) AggregateQuery
        +statistic(Statistic) AggregateQuery
        +percentile(double) AggregateQuery
        +histogram(const double*, int32_t) AggregateQuery
        +groupByProducerLabel() AggregateQuery
        +groupByLabelsOf(StageId) AggregateQuery
        +groupByParent() AggregateQuery
        +groupByRegionsOf(LayerId, ObjectQuery) AggregateQuery
        +includeUngrouped(bool) AggregateQuery
        +pixelSizeMicrometres(double) AggregateQuery
        +validate() void
    }

    class AggregateGroup {
        <<ThreadCompatible>>
        +kind() GroupBy
        +label() LabelId
        +labelName() cstr
        +object() ObjectId
        +count() int64_t
        +measured() int64_t
        +sum() double
        +mean() double
        +stdDev() double
        +min() double
        +max() double
        +percentileAt(int32_t) double
        +binAt(int32_t) int64_t
        +areaSquareMicrometres() double
        +densityPerSquareMillimetre() double
        +areaFraction() double
    }

    class AggregateResult {
        <<ThreadCompatible>>
        +groupCount() int32_t
        +groupAt(int32_t) AggregateGroup
        +toJson(char*, int32_t) int32_t
    }

    ObjectSource <|.. ObjectStore
    ObjectSink <|.. ObjectWriter
    EdgeSink <|.. EdgeWriter
    ObjectStore ..> ObjectWriter : writerForStage
    ObjectStore ..> Cursor : query returns
    EdgeStore ..> EdgeWriter : writerForStage
    EdgeStore ..> Cursor : childrenOf, originsOf
    ObjectWriter ..> EventJournal : one ObjectsAdded row per batch, same txn
    EdgeWriter ..> EventJournal : one EdgesAsserted row per batch, same txn
    AnnotationWriter ..> EventJournal : one ObjectsAnnotated row per batch, same txn
    AnnotationSink <|.. AnnotationWriter
    AnnotationStore *-- AnnotationWriter : writerForStage
    AnnotationStore ..> ObjectStore : foreign key on (layer, anchor)
    RasterRegistry *-- RasterWriter : writerForStage
    RasterWriter ..> EventJournal : RasterWritten, after the file closes
    EventJournal ..> EventCursor : subscribe
    EventCursor ..> Event
    GeoJsonImporter ..> ObjectWriter : attributed to the import stage
    GeoJsonImporter ..> ImportResult
    GeoJsonImporter ..> GeoJsonReader : one parser in the library
    AggregateQuery ..> AggregateResult : aggregate(Store, query, token)
    AggregateResult *-- AggregateGroup
    AggregateQuery ..> ObjectStore : selects its objects
```

**The writer owns the stage.** `writerForStage(StageId)` is the only way to get
one, and neither `emit` nor `assertParent` takes a stage — so attribution is a
property of the handle a caller was given rather than a value it fills in.
Three guarantees rest on that being unforgeable: `discardStage`,
`discardEdgesOfStage` and `discardAnnotationsOfStage` delete by stage
(UR-STG-6), `CompletedOnly` filters by the asserting stage's status
(UR-STG-5), and UR-STG-4's provenance would otherwise record whatever the
producer asserted.

**The raster path is the exception to everything in this drawing.** Its
pixels are a pyramidal TIFF beside the store, not rows, so its write is a file
followed by a transaction and cannot be atomic with one. `RasterWriter` commits
its row only after the file closes, leaving an unreferenced file rather than a
dangling row on a crash, and `Workspace::open` sweeps those (`03-storage.md`
3.8). Every other arrow here is one transaction.

**Three write paths, one ownership rule, two kinds of delete.** The drawing
now has a writer per table family, and they differ in what a discard destroys.
`discardStage` removes a stage's *objects*, and annotations hanging on them go
too, because the claim loses its subject. `discardEdgesOfStage` and
`discardAnnotationsOfStage` remove a stage's *claims* and leave every object
alone. An annotating stage therefore re-runs without disturbing the layer it
classifies, while re-running the layer's producer invalidates the classifier
through the ordinary `LayerRead` staleness path (D.5).

**Events are rows, not messages.** The dashed arrows from both writers to the
journal are a single transaction each: object rows, R\*Tree rows and one event
row commit together or not at all. A subscriber can never see an event for
objects that are not yet queryable, and nothing appears unannounced — which is
what makes the journal usable as a source of truth (UR-OBS-2) with no publish
step a crash can interrupt. There is no subscriber list, so an extra observer
costs the writer nothing.

Flush order between the writers is not incidental: an edge or an annotation may
name an object still sitting in an unflushed batch, so `EdgeWriter::flush`
verifies both endpoints exist, `AnnotationWriter::flush` verifies its subject
does, and `StageRunner` flushes objects first (D.5).

---

## D.5 `workspace`

```mermaid
classDiagram
    direction TB

    class Workspace {
        <<ThreadSafe accessors>>
        +create(cstr wsPath, cstr slidePath, int32_t scene, Configuration) WorkspacePtr
        +open(cstr wsPath, Configuration) WorkspacePtr
        +open(cstr wsPath, Configuration, double pixelSizeMicrons) WorkspacePtr
        +create(cstr wsPath, cstr slidePath, int32_t scene, Configuration, double pixelSizeMicrons) WorkspacePtr
        +openReadOnly(cstr wsPath, Configuration) WorkspacePtr
        +path() cstr
        +slidePath() cstr
        +sceneIndex() int32_t
        +isReadOnly() bool
        +pixelSizeMicrons() double
        +pixelSizeOverridden() bool
        +clearPixelSize() void
        +aggregate(AggregateQuery, CancellationToken) AggregateResult
        +scoreSummary(ObjectQuery, StageId, int32_t bins, int32_t positiveFrom, cstr classMeasurement, CancellationToken) ScoreSummary
        +store() StorePtr
        +scene() ScenePtr
        +configuration() Configuration
        +scratchConfiguration() Configuration
        +memoryBudget() MemoryBudgetPtr
        +layers() LayerRegistry
        +stages() StageRegistry
        +layerLifecycle() LayerLifecycle
        +close() void
    }

    class CoarseToFineSpec {
        <<ThreadConfined, sugar over StageDefinition>>
        +CoarseToFineSpec(cstr coarseName, cstr fineName)
        +coarse(PipelineSpec, LayerId) CoarseToFineSpec
        +fine(PipelineSpec, LayerId) CoarseToFineSpec
        +binding(cstr, LayerRasterContent) CoarseToFineSpec
        +restrictFineToCoarse(bool) CoarseToFineSpec
        +declareCoarseToFine(StageRegistry, CoarseToFineSpec, StageId&, StageId&) void
    }

    class StageDefinition {
        <<ThreadConfined>>
        +StageDefinition(cstr name)
        +readsLayer(LayerId) StageDefinition
        +writesLayer(LayerId) StageDefinition
        +annotatesLayer(LayerId) StageDefinition
        +readsLayerAsRaster(cstr, LayerId, LayerRasterContent) StageDefinition
        +readsLayerAsRaster(cstr, ObjectQuery, LayerRasterContent) StageDefinition
        +writesRaster(RasterId) StageDefinition
        +readsRaster(cstr, RasterId) StageDefinition
        +dependsOn(cstr stageName) StageDefinition
        +pipeline(PipelineSpec) StageDefinition
        +restrictToLayer(LayerId) StageDefinition
        +importsFile(ImportKind, cstr path) StageDefinition
        +importPolicy(ImportPolicy) StageDefinition
        +labelValue(int64_t, cstr label) StageDefinition
        +name() cstr
        +pipeline() PipelineSpec
        +readLayerCount() int32_t
        +readLayerAt(int32_t) LayerId
        +writtenLayerCount() int32_t
        +writtenLayerAt(int32_t) LayerId
        +annotatedLayerCount() int32_t
        +annotatedLayerAt(int32_t) LayerId
        +writesAnyRaster() bool
        +writtenRaster() RasterId
        +readRasterCount() int32_t
        +readRasterBindingAt(int32_t) cstr
        +readRasterAt(int32_t) RasterId
        +rasterLayerCount() int32_t
        +rasterBindingAt(int32_t) cstr
        +rasterLayerAt(int32_t) LayerId
        +rasterQueryAt(int32_t) ObjectQuery
        +rasterContentAt(int32_t) LayerRasterContent
        +explicitDependencyCount() int32_t
        +explicitDependencyAt(int32_t) cstr
        +hasLayerRestriction() bool
        +layerRestriction() LayerId
        +hasImport() bool
        +importKind() ImportKind
        +importPath() cstr
        +importPolicyValue() ImportPolicy
        +labelValueCount() int32_t
        +labelValueAt(int32_t) int64_t
        +labelNameAt(int32_t) cstr
    }

    class ImportKind {
        <<enumeration, storage>>
        GeoJson
        LabelMask
    }

    class StageRegistry {
        <<ThreadSafe>>
        +declare(StageDefinition) StageId
        +count() int32_t
        +at(int32_t) StageId
        +find(cstr name, StageId& out) bool
        +name(StageId) cstr
        +status(StageId) StageStatus
        +isStale(StageId) bool
        +configuration(StageId) cstr
        +completedAtUnixMs(StageId) int64_t
        +dependencyCount(StageId) int32_t
        +dependencyAt(StageId, int32_t) StageId
        +isExplicitDependency(StageId, int32_t) bool
        +unresolvedDependencyCount(StageId) int32_t
        +unresolvedDependencyAt(StageId, int32_t) cstr
        +isRunnable(StageId) bool
        +runBlocker(StageId, cstr&) RunBlocker
        +isUnreadable(StageId) bool
        +definition(StageId) StageDefinition
        +markStale(StageId) void
        +markAffectedStale(StageId) void
        +clearStale(StageId) void
        +staleness() StalenessGraph
    }

    class StageRunner {
        <<ThreadConfined>>
        +StageRunner(Workspace, StageId)
        +progress(ProgressObserver*) StageRunner
        +cancellation(CancellationToken) StageRunner
        +run() void
        +isRerun() bool
        +objectsWritten() int64_t
        +edgesAsserted() int64_t
        +derivedEdges() int64_t
        +truncatedObjects() int64_t
        +droppedPixels() int64_t
        +removedObjects() int64_t
        +keptWholeObjects() int64_t
        +oversizeObjects() int64_t
        +objectsImported() int64_t
        +labelsRegistered() int64_t
        +featuresSkipped() int64_t
        +objectsAnnotated() int64_t
        +objectsSkipped() int64_t
    }

    class StalenessGraph {
        <<ThreadSafe, read-only view>>
        +affectedCount(StageId) int32_t
        +affectedAt(StageId, int32_t) StageId
        +reasonAt(StageId, int32_t) StalenessReason
        +reasonDetailAt(StageId, int32_t) cstr
        +causeCount(StageId) int32_t
        +causeAt(StageId, int32_t) StageId
        +causeReasonAt(StageId, int32_t) StalenessReason
        +causeReasonDetailAt(StageId, int32_t) cstr
    }

    class LayerLifecycle {
        <<ThreadSafe>>
        +declareSemantic(cstr name, LayerId parent) LayerId
        +declarePrimitive(cstr name) LayerId
        +drop(LayerId primitive) void
        +isDropped(LayerId) bool
        +wasEverPopulated(LayerId) bool
        +droppedObjectCount(LayerId) int64_t
    }

    class Store {
        <<ThreadSafe>>
    }
    class Pipeline {
        <<pipeline module>>
    }
    class PipelineSpec {
        <<pipeline module>>
    }
    class MemoryBudget {
        <<core, ThreadSafe>>
    }
    class LayerRegistry {
        <<storage module>>
    }
    class ObjectWriter {
        <<storage module>>
    }
    class EdgeWriter {
        <<storage module>>
    }
    class TileMaskSource {
        <<core, interface, ThreadSafe>>
    }

    Workspace *-- StageRegistry
    Workspace *-- LayerLifecycle
    Workspace o-- Store : holds, hands out
    Workspace o-- MemoryBudget : one instance, shared with pipeline and storage
    StageDefinition *-- PipelineSpec : what to compute
    StageDefinition ..> ImportKind : or which file to import
    StageRegistry ..> StageDefinition : declare, derives the graph
    CoarseToFineSpec ..> StageDefinition : declareCoarseToFine builds two
    CoarseToFineSpec ..> StageRegistry : and declares them
    StageRunner ..> Workspace
    StageRunner ..> StageDefinition : reads
    StageRunner ..> Pipeline : constructs per run
    StageRunner ..> ObjectWriter : writerForStage, then flush first
    StageRunner ..> EdgeWriter : then flush second
    StageRunner ..> AnnotationWriter : then flush third
    StageRunner ..> TileMaskSource : makeLayerMaskSource, binds
    StageRunner ..> TileRasterSource : makeLayerRasterSource, or makeSceneRasterSource for a label mask, binds
    StageRunner ..> GeoJsonImporter : an import stage's GeoJSON file
    StageRunner ..> ObjectRule : an object stage's, applied to each selected object, then finished
    StageRunner ..> RasterWriter : writerForStage, flush last, abandon on failure
    StageRunner ..> StageRegistry : markAffectedStale along the staleness graph on re-run, clearStale on success
    StageRunner ..> ObjectStore : discardStage on re-run and on failure
    StageRunner ..> EdgeStore : discardEdgesOfStage
    StageRunner ..> AnnotationStore : discardAnnotationsOfStage
    StageRunner ..> RasterRegistry : discardRasterOfStage
    StageRegistry *-- StalenessGraph : derives, owns, exposes
    StalenessGraph ..> LayerRegistry : layer ordering and derived-from
    LayerLifecycle ..> LayerRegistry : delegates
```

**A stage is a `PipelineSpec` plus the things only a workspace can supply.**
The composition arrow is the whole of that split: the spec is *what to
compute*, a value needing no workspace; `StageDefinition` adds the durable
identity — a name, layer declarations, a layer restriction, explicit ordering —
and every one of those needs a store to mean anything.

An import stage has a file in place of the spec: `importsFile` with its policy and
label values. It writes one layer and takes no input, and `StageRunner` runs it
under the same gate, re-run and failure rules (`04-workspace.md` 4.2, 4.4).

**The dependency graph is derived, not declared.** `StageRegistry` computes it
`annotatesLayer` adds no edge of its own: it implies `readsLayer`, so a stage
that classifies a layer depends on the stage that wrote it and goes stale with
it by the path already drawn. It deliberately does *not* imply `writesLayer` —
an annotator contributes no objects to the layer, must not be recorded among
its writers, and must not have `discardStage` called against it on re-run.

Dependencies are derived
from `readsLayer`/`writesLayer`: stage *B* depends on *A* when *A* writes a
layer *B* reads. Recomputed on every `declare`, so a reader declared before its
writer resolves once the writer appears. `dependsOn` survives only for ordering
that is genuinely not a data dependency, and a definition using it where
`readsLayer` would do is a smell.

`StageRunner` is where the modules meet: it binds `restrictToLayer` to a
`TileMaskSource` over that layer — resolved one tile at a time, never as a
whole-slide polygon, because the union of a `cells` layer is gigabytes of
geometry — constructs the `Pipeline`, binds the declared layers by name, wires
the stage's writers, and flushes objects before edges. The restriction is the
one part of a stage that is *bound* rather than *specified*: it cannot live in
`PipelineSpec`, which must serialise and replay from a store alone, so it is
recorded on `StageDefinition` by layer name and bound here as a live object
(`05-pipeline.md` 5.4). It is also the one `MemoryBudget` instance
reaching both `pipeline` and `storage`, which is the only way UR-EXE-2's
ceiling can span raster tiles, object accumulation and store buffers at once.

`StageRunner`'s failure and re-run paths are what call the four
`discard...` calls, and `markAffectedStale`, which marks stale every stage the
staleness graph says a re-run invalidates (`04-workspace.md` 4.5). On a
re-run it marks those stages stale, then sets the stage `Running`, then
discards, so a crash part-way never leaves the stage `Complete` with its output
gone; on a failure or cancellation it abandons the raster writer, discards,
sets the counters to `{}`, and sets `Failed` with the error's text as outcome,
or `Cancelled` with outcome `cancelled`, with each step best effort so that the exception that propagates is
the run's own (`04-workspace.md` 4.4). The run slot that keeps a second runner
out of the workspace is an implementation detail of `Workspace` and is not a
class in this diagram.

**`StalenessGraph` is owned by `StageRegistry`, which resolves a gap this
drawing found.** It previously floated unconnected: 04 §4.5 specified the class
but nothing returned one, and it carried mutators (`propagateFrom`,
`requireNoStaleDependents`) overlapping the registry's `markStale` with no
stated boundary. The split is now by authority — the registry owns the durable
flag and is its only writer, the graph is a read-only view that says what a
re-run would invalidate and why a stage is stale, and `staleness()` is how a
caller reaches it.

**`declareCoarseToFine` is a free function, drawn with the spec it consumes.** It
validates the whole spec, then declares the coarse stage and the fine one through
`StageRegistry::declare`; the pair is not atomic. The graph follows five paths
(layer read, raster read, layer ordering, derived-from, explicit `dependsOn`), and
`markAffectedStale` marks what its forward answer lists in one locked pass. A
`dependsOn` may name a stage declared later: `unresolvedDependencyCount` and
`unresolvedDependencyAt` list the names not yet resolved, and such a stage is not
runnable until they are.

---

## D.6 `pipeline`

The only module that links OpenCV, and the framework UR-EXT-4 promises. It is
the first module of the `slideio-processor-engine` library, which links OpenCV
privately and SlideIO publicly (`05-pipeline.md` 5.11). Two
drawings: what an operation is and how a run is specified, then what executes
it.

### D.6.1 The operation contract and the spec

```mermaid
classDiagram
    direction TB

    class Operation {
        <<interface>>
        +name() cstr
        +arity() ChannelArity
        +requiresUniformTypes() bool
        +supportedTypes() DataTypeSet
        +halo() Halo
        +outputType(DataType) DataType
        +parameters() OperationParameters
        +apply(OperationContext) void
        +needsGlobalContext() bool
        +accumulate(OperationContext) void
        +combine(Operation other) void
        +finalizeAccumulation() void
        +resolveForRun(RunResolution) void
        +tileRequirement() TileRequirement
        +workingSetBytesPerLevelPixel() int64_t
        +producesObjects() bool
        +outputPlaneCount(int32_t inputPlanes) int32_t
        +workingSetBytesPerTile() int64_t
        +accumulatedStateBytes(int32_t planeCount) int64_t
        +accumulatedStateBytesOver(int64_t levelPixels, int32_t planeCount) int64_t
        +objectsAreEightConnected() bool
        +finishObject(ObjectRecord, ObjectFinishContext) bool
        +finishesObjects() bool
        +provenanceBinding() cstr or null
        +provenanceEdge() EmitEdge
        +readsSceneInput() bool
    }

    class EmitEdge {
        <<enumeration>>
        DerivedFrom
        Contains
        NoEdge
    }

    class RunResolution {
        <<POD>>
        +int32_t level
        +int64_t levelPixels
        +int64_t tileWidth
        +int64_t tileHeight
        +int64_t haloedPixels
        +int64_t largestHaloedTileArea
        +int32_t planeCount
        +int64_t stateBudgetBytes
    }

    class ObjectFinishContext {
        <<POD>>
        +double pixelSizeMicrons
        +int32_t level
        +double levelScale
        +int64_t provenance
        +int64_t joinKey
    }

    class OperationContext {
        <<ThreadConfined>>
        +input() BlockView
        +output() BlockView
        +objectSink() ObjectSink* or null
        +edgeSink() EdgeSink* or null
        +annotationSink() AnnotationSink* or null
        +auxiliary(cstr name) BlockView* or null
        +targetLayer() LayerId
        +level() int32_t
        +tileRectAtLevel() Rect64
        +haloRectAtLevel() Rect64
        +tileRect() Rect64
        +haloRect() Rect64
        +levelScale() double
        +pixelSizeMicrons() double
        +toLevel0(Point64) Point64
        +toLevel0(Polygon) Polygon
        +channels() ChannelSelection
        +cancellation() CancellationToken
        +mask() RasterMask* or null
        +admitsAnchor(Point64 anchorLevel0) bool
        +emitSeamFragment(Polygon, LayerId, const IntensityPartial* p, int32_t n) void
        +emitSeamFragment(Polygon, LayerId, const IntensityPartial* p, int32_t n, int64_t joinKey) void
        +emitSeamFragment(Polygon, LayerId, const IntensityPartial* p, int32_t n, int64_t joinKey, int64_t provenance) void
        +emitObject(ObjectRecord, int64_t provenance) void
        +emitObject(ObjectRecord&& record, int64_t provenance) void
        +auxiliaryLayer(cstr name) LayerId
    }

    class RasterMask {
        <<core, ThreadCompatible>>
        +test(Point64 levelPoint) bool
        +testLevel0(Point64 slidePoint) bool
    }

    class Halo {
        <<POD>>
        +int32_t left, top, right, bottom
        +uniform(int32_t) Halo
        +none() Halo
        +isEmpty() bool
    }

    class ChannelArity {
        <<enumeration>>
        PerChannel
        Joint
    }

    class TileRequirement {
        <<enumeration>>
        Halo
        WholeLevel
    }

    class IntensityPartial {
        <<POD>>
        +int64_t count
        +double sum, sumOfSquares
        +double minimum, maximum
        +int32_t channel
    }

    class StandardMeasurements {
        <<free functions>>
        +applyStandardMeasurements(Polygon level0, const IntensityPartial* p, int32_t n, MeasurementSet& out) void
        +applyStandardMeasurements(Polygon level0, const IntensityPartial* p, int32_t n, MeasurementSet& out, double integratedLevelScale) void
    }

    class OperationParameters {
        <<ThreadCompatible>>
        +setInt(cstr key, int64_t) OperationParameters
        +setDouble(cstr key, double) OperationParameters
        +setBool(cstr key, bool) OperationParameters
        +setString(cstr key, cstr) OperationParameters
        +setDoubleArray(cstr key, const double* v, int32_t n) OperationParameters
        +getInt(cstr key, int64_t& out) bool
        +getString(cstr key, cstr fallback) cstr
        +toJson(char* buf, int32_t cap) int32_t
    }

    class OperationFactory {
        <<interface>>
        +create(OperationParameters) OperationPtr
        +name() cstr
        +arity() ChannelArity
        +requiresUniformTypes() bool
        +supportedTypes() DataTypeSet
        +halo() Halo
        +correctnessReference() cstr
        +complexityNote() cstr
        +tileRequirement() TileRequirement
        +workingSetBytesPerLevelPixel() int64_t
        +producesObjects() bool
        +outputPlaneCount(int32_t inputPlanes) int32_t
        +workingSetBytesPerTile() int64_t
        +accumulatedStateBytes(int32_t planeCount) int64_t
        +accumulatedStateBytesOver(int64_t levelPixels, int32_t planeCount) int64_t
    }

    class OperationCatalog {
        <<ThreadSafe>>
        +instance() OperationCatalog
        +registerFactory(OperationFactoryPtr) void
        +isRegistered(cstr name) bool
        +create(cstr name, OperationParameters) OperationPtr
        +nameAt(int32_t) cstr
        +supportedTypes(cstr name) DataTypeSet
        +correctnessReference(cstr name) cstr
        +tileRequirement(cstr name) TileRequirement
        +workingSetBytesPerLevelPixel(cstr name) int64_t
        +producesObjects(cstr name) bool
        +outputPlaneCount(cstr name, int32_t inputPlanes) int32_t
        +workingSetBytesPerTile(cstr name) int64_t
        +accumulatedStateBytes(cstr name, int32_t planeCount) int64_t
        +accumulatedStateBytesOver(cstr name, int64_t levelPixels, int32_t planeCount) int64_t
        +forEachParameter(cstr name, visit, void* context) void
        +describe(cstr name, char* buf, int32_t cap) int32_t
        +describeAll(char* buf, int32_t cap) int32_t
        +registerRuleFactory(ObjectRuleFactoryPtr) void
        +isRule(cstr name) bool
        +createRule(cstr name, OperationParameters) ObjectRulePtr
        +ruleWritesRaster(cstr name, DataType& type, int32_t& planes) bool
        +ruleCount() int32_t
        +ruleNameAt(int32_t) cstr
        +writeSupportMatrix(cstr path) int64_t
    }

    class ObjectRuleFactory {
        <<interface>>
        +name() cstr
        +create(OperationParameters) ObjectRulePtr
        +description() cstr
        +forEachParameter(visit, void* context) void
        +correctnessReference() cstr
        +writtenRasterFormat(DataType& type, int32_t& planes) bool
    }

    class ObjectRule {
        <<interface, ThreadConfined>>
        +name() cstr
        +validate(RuleContext, StageDeclarationView) void
        +prepare(RuleContext, ObjectQuery selection) void
        +apply(ObjectView, AnnotationSink) bool
        +finish(RuleContext) void
    }

    class RuleContext {
        <<interface, ThreadConfined>>
        +objects() ObjectSource
        +view(ObjectRecord) ObjectView
        +labels() LabelResolver
        +stageNamed(cstr) StageId
        +layerNamed(cstr) LayerId
        +stageRule(StageId, cstr& name, OperationParameters& out) bool
        +pixelSizeMicrometres(double& out) bool
        +cancellation() CancellationToken
        +edges() EdgeSink
        +parentLayer(LayerId) LayerId
        +parentOf(ObjectId, ObjectId& out) bool
        +raster() RasterSink
        +sceneRect() Rect64
        +memoryCeilingBytes() int64_t
    }

    class LabelResolver {
        <<interface, ThreadConfined>>
        +find(cstr) LabelId
        +add(cstr) LabelId
        +nameOf(LabelId) cstr
    }

    class StageDeclarationView {
        <<interface, read-only>>
        +stageName() cstr
        +readsLayerNamed(cstr) bool
        +dependsOnStage(cstr) bool
        +selectionLayer() LayerId
        +writesAnyRaster() bool
    }

    class ObjectView {
        <<ThreadCompatible, non-owning>>
        +ObjectView(ObjectRecord, AnnotationStore)
        +record() ObjectRecord
        +id() ObjectId
        +measurement(cstr name, double& out) bool
        +assertedMeasurement(cstr name, StageId, double& out) bool
    }

    class PipelineSpec {
        <<ThreadConfined to build>>
        +channels(ChannelSelection) PipelineSpec
        +restrictTo(Rect64) PipelineSpec
        +restrictToPolygon(Polygon) PipelineSpec
        +analysisLevel(int32_t) PipelineSpec
        +operation(cstr name, OperationParameters) PipelineSpec
        +then(OperationPtr) PipelineSpec
        +operationName(int32_t) cstr
        +operationParameters(int32_t) OperationParameters
        +toJson(char* buf, int32_t cap) int32_t
        +fromJson(cstr json) PipelineSpec
        +equals(PipelineSpec) bool
    }

    class BlockView {
        <<core module>>
    }
    class ObjectSink {
        <<core, interface>>
    }
    class EdgeSink {
        <<core, interface>>
    }
    class AnnotationStore {
        <<storage module>>
    }

    Operation ..> OperationContext : apply
    Operation ..> EmitEdge : provenanceEdge
    Operation *-- OperationParameters : parameters() lowers it back to a spec entry
    Operation ..> Halo
    Operation ..> ChannelArity
    Operation ..> TileRequirement : whole-level layout, forced and budgeted at validate
    Operation ..> ObjectFinishContext : finishObject, once per object
    Operation ..> RunResolution : resolveForRun, once per validate
    OperationContext ..> IntensityPartial : carried by a seam fragment
    StandardMeasurements ..> IntensityPartial : one formula, in-tile and merged
    OperationFactory ..> Operation : creates
    OperationCatalog o-- OperationFactory : registered by name
    OperationCatalog ..> OperationParameters : create
    OperationCatalog o-- ObjectRuleFactory : registered by name, beside the operations
    ObjectRuleFactory ..> ObjectRule : creates
    ObjectRule ..> RuleContext : validate, prepare and finish
    ObjectRule ..> StageDeclarationView : validate
    ObjectRule ..> ObjectView : apply, once per selected object
    RuleContext ..> ObjectView : view
    RuleContext *-- LabelResolver : labels
    RuleContext ..> EdgeSink : parent edges
    RuleContext ..> RasterSink : the stage's raster, in finish
    ObjectView ..> AnnotationStore : asserted measurements
    PipelineSpec *-- OperationParameters : one bag per entry
    PipelineSpec ..> OperationCatalog : names resolved at validate, not at append
    PipelineSpec ..> Operation : then() lowers to name plus bag
    OperationContext ..> BlockView : input and output
    OperationContext ..> ObjectSink : emitted objects
    OperationContext ..> EdgeSink : asserted containment
    OperationContext ..> RasterMask : advisory, over the halo rect
```

`Operation::parameters()` is the pivot the whole recording story turns on.
Without it a constructed `OperationPtr` is opaque — executable but not
describable — so `then(op)` could not lower to the same entry that
`operation(name, bag)` produces, a pipeline built from typed factories could
never be written to a stage record, and `PipelineSpec::fromJson` would have
nothing to reconstruct. It costs an extension author one stored member, and a
conformance test round-trips every catalog operation through
`create(name(), parameters())`.

`OperationContext` names **both coordinate spaces** — `tileRectAtLevel` versus
`tileRect` — because an operation walks `input()` in level pixels and must emit
in level-0 (UR-SEG-4). `toLevel0` means that conversion has one implementation
rather than one per author: `SeamMerger` joins fragments by exact vertex
coincidence, so two authors rounding differently at a shared seam produce
objects that never join.

`mask()` is **advisory** and the arrow is dashed for that reason. An operation
that reads it skips work it would otherwise do and discard; an operation that
ignores it is still correct, because the framework filters emitted objects
against the same mask downstream of `SeamMerger` (`05-pipeline.md` 5.5).
Correctness is not placed on the extension interface, because UR-EXT-2 lets
anyone implement one and a forgotten check would silently violate UR-STG-3.

The catalog is what keeps `algorithm` a leaf. `workspace` resolves stages
against it by name and never links it, though its built-in object rules read their
parameters through `algorithm`'s internal reader and `object.neighbours` and
`object.relate` use its internal `detail::centroidOf`, and a user-defined operation
registers exactly as a built-in does (UR-EXT-5).

An `ObjectRule` works on stored objects instead of pixels, so it shares the
catalog with the operations but not their interface: a name is one or the
other, and each is refused by name where the other is expected. `workspace`
implements `RuleContext`, `LabelResolver` and `StageDeclarationView`
(`05-pipeline.md` 5.3a). Its rules `object.relate` and `object.overlap` share the internal
`detail::ClassFilter` and `detail::ParentEdges` (`06-algorithm.md` 6.11).

`OperationFactory` mirrors the operation's declarations so the catalog can
answer before constructing anything, but only five of them are checked on every
`create`: `name`, `arity`, `requiresUniformTypes`, `supportedTypes` and
`producesObjects`, which cannot depend on parameters. `halo`,
`tileRequirement`, `workingSetBytesPerLevelPixel`, `outputPlaneCount`,
`workingSetBytesPerTile`, `accumulatedStateBytes` and
`accumulatedStateBytesOver` can, so on the factory and
through the catalog they
describe the operation built from default parameters, and the instance is
authoritative (`05-pipeline.md` 5.3).

`workingSetBytesPerLevelPixel` and `workingSetBytesPerTile` are the
operation's own working memory for one call, per pixel of the rect it is given
and per call. Each tile's memory reservation adds the largest of its
operations' working sets to the framework's buffers, so a run is refused before
it starts when that does not fit the ceiling (`05-pipeline.md` 5.5).
`TileRequirement` is how an operation says it needs the whole analysis level in
one block. For such a chain `validate()` lays the run out as a single tile and
refuses it, before a pixel is read, when the level and the declared working
sets do not fit the budget (`05-pipeline.md` 5.1, 5.5).
`accumulatedStateBytes(planeCount)` is what a global-context operation's
instance holds between calls. The run reserves it for the run's instance and
for the per-tile instances the fold may hold, bounds those instances by slots,
and is refused before it starts when a tile, the states and one more instance
do not fit the ceiling (`05-pipeline.md` 5.5, 5.8, 5.9).
`accumulatedStateBytesOver(levelPixels, planeCount)` is the growth of that state
with the level pixels an instance has seen, for an operation whose state is a
region graph: each tile instance is charged it over the grid's largest tile
grown by the chain's halo, and the run's instance over the sum of every tile so
grown. `resolveForRun` is the one call that may change `parameters()` and the
two state declarations: `validate()` makes it once per operation, in chain
order, with a `RunResolution` of the level, the grid and the state budget left,
so that `segment.multiresolution` can derive its seed scale from the memory
ceiling and write it into its own bag, which the run's instances are created
from and `Pipeline::resolvedParameters` exposes (`05-pipeline.md` 5.1, 5.5).
`IntensityPartial` lives beside `Operation` because a seam fragment carries it
and `applyStandardMeasurements` consumes it: one formula measures an object
finished in one tile and the same object merged from fragments, which UR-SEG-3
requires to agree.

`finishObject` extends the same argument past the standard measurements. An
object found whole in one tile and one merged from fragments reach the sink by
different roads, and both pass through their producer's `finishObject`, with
the run's pixel size and level in an `ObjectFinishContext`, so selected
measurements, calibrated units, area filters and hole removal are one rule for
both (`05-pipeline.md` 5.1). It is why a layer has at most one producer in a
run. An operation whose `finishesObjects` is false has no finishing step, and
its objects pass on uncopied, as a layer with no producer's do.
`objectsAreEightConnected` tells the merger, per layer, to join fragments
whose pixels meet diagonally across a seam, and `emitSeamFragment`'s join key
keeps apart regions that touch across one: fragments join only within one
layer and one key (`05-pipeline.md` 5.7). `pixelSizeMicrons` is the scene's
level-0 pixel size, so calibration needs no parameter.

### D.6.2 Execution

```mermaid
classDiagram
    direction TB

    class Pipeline {
        <<ThreadConfined to configure>>
        +Pipeline(shared_ptr~Scene~, Configuration, PipelineSpec)
        +memoryBudget(MemoryBudgetPtr) Pipeline
        +stageName(cstr) Pipeline
        +pixelSizeMicrons(double) Pipeline
        +edgeSink(EdgeSink*) Pipeline
        +annotationSink(AnnotationSink*) Pipeline
        +auxiliaryRaster(cstr, TileRasterSource*) Pipeline
        +auxiliaryRaster(cstr, TileRasterSource*, LayerId) Pipeline
        +rasterSink(RasterSink*) Pipeline
        +maskSource(TileMaskSource*) Pipeline
        +bindLayer(cstr name, LayerId) Pipeline
        +spec() PipelineSpec
        +analysisLevel() int32_t
        +resolvedParameters(int32_t index) OperationParameters
        +asScene() shared_ptr~Scene~
        +runInto(ObjectSink, ProgressObserver*, CancellationToken) void
        +run(ProgressObserver*, CancellationToken) void
        +provenanceEdgeCount() int64_t
        +levelCount() int32_t
        +rect(int32_t level) Rect64
        +readBlock(int32_t level, Rect64, BlockView& out) void
        +validate() void
    }

    class TileGrid {
        <<Immutable>>
        +TileGrid(Rect64 regionAtLevel, int32_t level, int32_t tw, int32_t th, LevelSelector)
        +level() int32_t
        +tileCount() int64_t
        +tileRectAtLevel(int64_t) Rect64
        +tileRectAtLevelWithHalo(int64_t, Halo) Rect64
        +tileRect(int64_t) Rect64
        +tileIndex(int64_t col, int64_t row) int64_t
        +isEdgeTile(int64_t) bool
    }

    class LevelSelector {
        <<Immutable>>
        +LevelSelector(shared_ptr~Scene~)
        +levelForScale(double) int32_t
        +levelForSize(int64_t w, int64_t h) int32_t
        +scaleOfLevel(int32_t) double
        +mapToLevel(Rect64 level0, int32_t) Rect64
        +mapToLevel0(Rect64 levelRect, int32_t) Rect64
        +mapToLevel0(Polygon, int32_t) Polygon
    }

    class SeamMerger {
        <<ThreadSafe>>
        +SeamMerger(TileGrid, MemoryBudgetPtr, cstr scratchDirectory)
        +addFragment(int64_t tile, Polygon, LayerId, const IntensityPartial* p, int32_t n, int64_t joinKey, int64_t provenance, bool admitAtTag) void
        +notifyTileComplete(int64_t tile, ObjectSink) void
        +resolve(ObjectSink, ProgressObserver*, CancellationToken) void
        +fragmentCount() int64_t
        +mergedObjectCount() int64_t
        +residentFragmentCount() int64_t
        +spilledFragmentCount() int64_t
        +spilledBytes() int64_t
        +largestComponentFragmentCount() int64_t
    }

    class PipelineSceneSource {
        <<detail, ThreadSafe>>
        +levelCount() int32_t
        +rect(int32_t level) Rect64
        +readBlock(int32_t level, Rect64, BlockView& out) void
        +metadata() SceneMetadata
        +readLevelBlock(int level, Rect, Size, channels, buffer) bool
        +supportsConcurrentReads() bool
    }

    class ISceneSource {
        <<SlideIO, interface>>
    }

    class IntensityPartial {
        <<POD, declared in operation.hpp>>
    }

    class Reduction {
        <<interface>>
        +accumulate(BlockView, int64_t tileIndex) void
        +combine(Reduction other) void
        +isOrderIndependent() bool
    }

    class Histogram64 {
        +Histogram64(int32_t bins, double min, double max)
        +bin(int32_t) int64_t
        +totalCount() int64_t
    }

    class MinMax {
        +MinMax()
        +isEmpty() bool
        +minimum() double
        +maximum() double
    }

    class WorkerPool {
        <<ThreadSafe>>
        +WorkerPool(int32_t workerCount, MemoryBudgetPtr)
        +workerCount() int32_t
        +waitIdle() void
        +shutdown() void
    }

    class TileExecutor {
        <<ThreadSafe>>
        +TileExecutor(TileGrid, WorkerPool, Configuration)
        +run(Pipeline, ObjectSink, ProgressObserver*, CancellationToken) void
        +tilesCompleted() int64_t
        +tilesTotal() int64_t
    }

    class Backend {
        <<Immutable>>
        +instance() Backend
        +name() cstr
        +version() cstr
        +supports(DataType) bool
        +supportedTypes() DataTypeSet
        +toBackendDepth(DataType) int32_t
        +fromBackendDepth(int32_t) DataType
    }

    class PipelineSpec {
        <<pipeline>>
    }
    class Operation {
        <<pipeline, interface>>
    }
    class ObjectSink {
        <<core, interface>>
    }
    class MemoryBudget {
        <<core, interface>>
    }

    Reduction <|-- Histogram64
    Reduction <|-- MinMax
    Pipeline *-- PipelineSpec : copied at construction
    Pipeline o-- MemoryBudget : shared with storage
    Pipeline ..> TileGrid : lays out at the analysis level
    Pipeline ..> LevelSelector : chooses the level
    Pipeline ..> TileExecutor : eager path
    Pipeline o-- PipelineSceneSource : lazy path, built on first use, shared with its scene
    ISceneSource <|.. PipelineSceneSource
    PipelineSceneSource o-- MemoryBudget : tile bytes, never waited for on a marked thread
    Pipeline ..> Operation : validates declarations first
    TileGrid o-- LevelSelector : one mapping, used by every tile
    TileExecutor o-- WorkerPool
    TileExecutor *-- SeamMerger : one per run that produces objects
    TileExecutor ..> SeamMerger : notifyTileComplete per tile
    SeamMerger o-- TileGrid
    SeamMerger ..> IntensityPartial : carried per fragment
    SeamMerger ..> ObjectSink : merged objects, during the pass, through each producer's finishObject
    Operation ..> Reduction : global-context operations accumulate
    Pipeline ..> Backend : the one OpenCV seam
```

**The grid is laid out at the analysis level, not at level 0**, and
`TileGrid o-- LevelSelector` is why that is safe. Real pyramids are not
obliged to be dyadic — SVS levels routinely report factors like 4.0001 — so a
level-0 tile boundary can land part-way through a level pixel, leaving
adjacent tiles' fragments offset by up to one level pixel after mapping back.
`SeamMerger` keys on **exact** vertex coincidence, so offset fragments never
join: one nucleus becomes two objects, each plausible, with no error raised.
Laying tile boundaries on integers in the space the pixels live in and
deriving the level-0 rectangles from them through one mapping removes the
possibility rather than narrowing it (UR-SEG-3, UR-QA-2, UR-QA-3).

`TileExecutor ··> SeamMerger : notifyTileComplete` is the memory argument. A
component closes as soon as every tile it holds or expects has completed — it
does not need the pass to finish — so most merged objects are emitted *during*
the tile pass and the resident set is proportional to the frontier of in-flight
tiles rather than to the slide. Held to the end instead, the reference scale
gives ~10⁶ fragments at 700 B–1 KB each: ~700 MB against a 2 GB ceiling, and
roughly double that at 512 px tiles. The test that proves correctness across
three tile sizes is then no longer the test most likely to exhaust memory.

`TileExecutor *-- SeamMerger` is per run: the executor creates a merger, in a
scratch directory of the run's own, only when some operation of the chain
produces objects, reports every tile to it (skipped ones too), calls `resolve`
only on success, and destroys it — reservations released, spill file and
directory removed — on every path (`05-pipeline.md` 5.5, 5.7). The merger
reserves each held fragment's bytes from the run's `MemoryBudget` but **never
waits** for them: short of memory it spills the oldest-opened components, then
the incoming fragment itself, since the bytes it would wait for may be held by
the very tile calling it. Before the first tile the executor declares to the
merger the layers whose producers' objects are 8-connected, and it wraps the
run's sink in a private finishing sink that hands each record, by its layer, to
the producing operation's `finishObject`; the tile filter and the merger both
emit into that wrapper (`05-pipeline.md` 5.1, 5.5). A fragment's join key waits
with its contacts in memory, so the spill file's records are unchanged.

`PipelineSceneSource` is the lazy path behind `levelCount`, `rect`,
`readBlock` and `asScene`: a `detail::` class implementing SlideIO's
`ISceneSource`, built once from a snapshot of the bindings that matter to
pixels and handed to `slideio::makeScene`. Its level 0 is the analysis level,
at scale 1, and its levels mirror the source's from there. Each tile it
evaluates reserves memory from the pipeline's budget, but on a thread already
holding a tile reservation — a worker of another pipeline reading this scene —
it only tries, and evaluates unreserved when the bytes do not fit, so nested
pipelines sharing one budget cannot deadlock (`05-pipeline.md` 5.5).

`Reduction::isOrderIndependent()` exists because float addition is not
associative. Integer accumulators return `true` and combine in any order;
float ones return `false` and the framework combines them in canonical tile
order. Placing that rule in the framework rather than in each algorithm is
what makes it enforceable — a float reduction combined in completion order
makes UR-QA-3 fail intermittently and irreproducibly.

`Pipeline::stageName` is the one addition to the pipeline's configuration
surface beyond the bindings: the name the executor reports to
`ProgressObserver::onProgress` and puts in every `TileError`'s context, set by
`StageRunner` to the stage's own name (`04-workspace.md` 4.4). The executor
classes are as drawn, and `Pipeline ..> TileExecutor` carries the whole eager
run: a global-context chain makes one accumulation pass per such operation
before the final pass, and `TileExecutor::tilesTotal` counts every pass
(`05-pipeline.md` 5.8, 5.9).

`Pipeline::asScene()` returns a `std::shared_ptr<slideio::Scene>` — drawn as
`shared_ptr~Scene~`, never `ScenePtr`, because SlideIO defines `ScenePtr` as a
macro (`05-pipeline.md` 5.5) — and is the lazy path of
UR-EXE-1. It is implementable only through the SlideIO addition specified in
[the scene-source design](../2026-10-08-scene-source-design.md); the spike
found no route to it from the public reader API alone. It is built on that
addition (`ISceneSource`, `SceneMetadata`, `makeScene`), as drawn above.

**Provenance runs beside the record, not in it.** `ObjectFinishContext`,
`OperationContext::emitObject`, the six-argument `emitSeamFragment`,
`SeamMerger::addFragment`'s `provenance` and `ObjectSink::emitTagged` all carry
one `int64_t`, the packed anchor of the object an emitted object derives from.
`ObjectRecord` has no such field, because it is stored and is part of the
format. `Operation::provenanceBinding` names the auxiliary raster binding the
tags refer to, `Pipeline::auxiliaryRaster` with a `LayerId` records the layer
behind it, and `Pipeline::runInto` asserts the edges from a
per-run buffer after the object flush (`05-pipeline.md` 5.1, 5.5, 5.7). Which edge
is the producer's `Operation::provenanceEdge`, an `EmitEdge`: a derived-from edge
from the stored object to the tagged one (the default), a parent edge with the
tagged object as child (`Contains`), or none (`NoEdge`); `OperationContext`
is unchanged, the tag still being the `provenance` argument of `emitObject`.

### D.6.3 Block chains

```mermaid
classDiagram
    direction TB

    class BlockInputs {
        <<POD>>
        +BlockView* input
        +BlockView* sourceInput
        +Rect64 rectAtLevel
        +int32_t level
        +double levelScale
        +double pixelSizeMicrons
    }

    class BlockChain {
        <<ThreadCompatible to build>>
        +fromJson(cstr operationsJson) BlockChain
        +BlockChain()
        +add(cstr name, OperationParameters) BlockChain
        +validate(DataType, int32_t planeCount) void
        +empty() bool
        +size() int32_t
        +halo() Halo
        +outputType(DataType, int32_t planeCount) DataType
        +outputPlaneCount(int32_t) int32_t
        +producesObjects() bool
        +workingSetBytesPerPixel(DataType, int32_t planeCount) int64_t
        +workingSetBytesPerCall() int64_t
        +evaluate(BlockInputs, BlockView& out, CancellationToken) void
        +toJson(char* buffer, int32_t capacity) int32_t
    }

    class OperationCatalog {
        <<pipeline module>>
    }
    class Operation {
        <<interface>>
    }
    class OperationContext {
        <<ThreadConfined>>
    }
    class BlockView {
        <<core module>>
    }
    class PipelineSpec {
        <<pipeline module>>
    }

    BlockChain ..> OperationCatalog : every step is created through it
    BlockChain o-- Operation : ordered steps, shared by copies
    BlockChain ..> BlockInputs : evaluate
    BlockChain ..> BlockView : input planes and the last step's output
    BlockChain ..> OperationContext : builds one per step, discarding sinks
    BlockChain ..> PipelineSpec : reads its operations array
```

`BlockChain` is public engine API for the reason `05-pipeline.md` 5.12 gives: an
operation in `algorithm` must not reach `pipeline/detail`, and
`segment.refine_objects` evaluates one chain per selected object. The classes
that build the per-step contexts, `OperationContextAccess` and the chain step,
are `detail::` and not drawn.

---

## D.7 `algorithm`

A leaf: nothing depends on its operations, and it compiles against public headers only, so
UR-EXT-2 holds for the whole catalog rather than for one demonstration filter.

```mermaid
classDiagram
    direction TB

    class Operation {
        <<pipeline, interface>>
    }
    class OperationParameters {
        <<pipeline>>
    }
    class OperationCatalog {
        <<pipeline, ThreadSafe>>
    }

    class registry {
        <<free functions>>
        +registerBuiltinOperations() void
        +registerPixelOperations() void
        +registerSegmentationOperations() void
        +registerMeasurementOperations() void
    }

    class colourFactories {
        <<free functions>>
        +makeColourConvert(ColourSpace from, ColourSpace to) OperationPtr
        +makeStainDeconvolution(StainVectors) OperationPtr
    }

    class ColourSpace {
        <<enumeration>>
        Rgb
        Grey
        Hsv
        Lab
    }

    class StainVectors {
        <<ThreadCompatible>>
        +hematoxylinEosin() StainVectors
        +hematoxylinDab() StainVectors
        +count() int32_t
        +setVector(int32_t, double r, double g, double b) void
        +getVector(int32_t, double& r, double& g, double& b) void
        +stainName(int32_t) cstr
        +setStainName(int32_t, cstr) void
    }

    class filterFactories {
        <<free functions>>
        +makeGaussianBlur(double sigma, int32_t kernel) OperationPtr
        +makeMedianBlur(int32_t kernel) OperationPtr
        +makeSobel(int32_t dx, int32_t dy, int32_t kernel) OperationPtr
        +makeScharr(int32_t dx, int32_t dy) OperationPtr
        +makeLaplacian(int32_t kernel) OperationPtr
        +makeBlobResponse(double sigmaMinPx, double sigmaMaxPx, int32_t scales, BlobPolarity) OperationPtr
        +makeCanny(double low, double high, int32_t aperture) OperationPtr
        +makeBilateralFilter(int32_t d, double sc, double ss) OperationPtr
        +makeDistanceWeight(int32_t maximumDistancePx) OperationPtr
        +makeErode(StructuringElement, int32_t n) OperationPtr
        +makeDilate(StructuringElement, int32_t n) OperationPtr
        +makeOpen(StructuringElement, int32_t n) OperationPtr
        +makeClose(StructuringElement, int32_t n) OperationPtr
    }

    class BlobPolarity {
        <<enumeration>>
        Bright
        Dark
    }

    class BorderMode {
        <<enumeration>>
        Reflect
        Replicate
        Constant
    }

    class StructuringShape {
        <<enumeration>>
        Rectangle
        Ellipse
        Cross
    }

    class StructuringElement {
        <<ThreadCompatible>>
        +StructuringElement(StructuringShape, int32_t w, int32_t h)
        +custom(const uint8_t* mask, int32_t w, int32_t h) StructuringElement
        +width() int32_t
        +height() int32_t
    }

    class thresholdFactories {
        <<free functions>>
        +makeFixedThreshold(double, ThresholdDirection) OperationPtr
        +makeOtsuThreshold(ThresholdDirection) OperationPtr
        +makeMultiOtsuThreshold(int32_t classes, int32_t cut, ThresholdDirection) OperationPtr
        +makePercentileThreshold(double, ThresholdDirection) OperationPtr
        +makeAdaptiveThreshold(AdaptiveMethod, int32_t block, double offset, ThresholdDirection) OperationPtr
    }

    class HistogramThresholdOperation {
        <<internal, abstract, ThreadCompatible>>
        +accumulate(OperationContext) void
        +combine(Operation other) void
        +finalizeAccumulation() void
        +apply(OperationContext) void
        #thresholdBin(counts) int64_t*
        #finaliseScratchBytes() int64_t
    }

    class OtsuThresholdOperation {
        <<internal>>
        +name() cstr
    }

    class MultiOtsuThresholdOperation {
        <<internal>>
        +name() cstr
        -classes int32_t
        -cut int32_t
    }

    class PercentileThresholdOperation {
        <<internal>>
        +name() cstr
        -percentile double
    }

    class ThresholdDirection {
        <<enumeration>>
        Above
        Below
    }

    class AdaptiveMethod {
        <<enumeration>>
        Mean
        Gaussian
    }

    class convertFactories {
        <<free functions>>
        +makeTypeConvert(DataType, RoundingMode, OverflowMode) OperationPtr
    }

    class fromAuxiliaryFactory {
        <<free functions>>
        +makeFromAuxiliary(cstr auxiliaryName, DataType, int32_t plane, int32_t planeCount) OperationPtr
    }

    class textureFactories {
        <<free functions>>
        +makePixelTexture(PixelTextureParameters) OperationPtr
    }

    class PixelTextureParameters {
        <<ThreadCompatible>>
        +features(cstr list) PixelTextureParameters
        +levels(int32_t) PixelTextureParameters
        +range(double minimum, double maximum) PixelTextureParameters
        +distancesPx(cstr list) PixelTextureParameters
        +windowPx(int32_t) PixelTextureParameters
    }

    class measureFactories {
        <<free functions>>
        +makeMeasureIntensity(MeasureIntensityParameters) OperationPtr
        +makeMeasureTexture(MeasureTextureParameters) OperationPtr
        +makeMeasureSpots(MeasureSpotsParameters) OperationPtr
    }

    class MeasureIntensityParameters {
        <<ThreadCompatible>>
        +objects(cstr auxiliaryName) MeasureIntensityParameters
        +measurements(MeasurementSelection) MeasureIntensityParameters
        +maximumObjectSizePx(int32_t) MeasureIntensityParameters
        +prefix(cstr) MeasureIntensityParameters
    }

    class MeasureTextureParameters {
        <<ThreadCompatible>>
        +objects(cstr bindingName) MeasureTextureParameters
        +features(cstr list) MeasureTextureParameters
        +levels(int32_t) MeasureTextureParameters
        +range(double minimum, double maximum) MeasureTextureParameters
        +distancesPx(cstr list) MeasureTextureParameters
        +windowPx(int32_t) MeasureTextureParameters
        +maximumObjectSizePx(int32_t) MeasureTextureParameters
        +prefix(cstr) MeasureTextureParameters
    }

    class MeasureSpotsParameters {
        <<ThreadCompatible>>
        +objects(cstr bindingName) MeasureSpotsParameters
        +sigmaMinPx(double) MeasureSpotsParameters
        +sigmaMaxPx(double) MeasureSpotsParameters
        +scales(int32_t) MeasureSpotsParameters
        +polarity(BlobPolarity) MeasureSpotsParameters
        +minimumDistancePx(int32_t) MeasureSpotsParameters
        +minimumValue(double) MeasureSpotsParameters
        +ratios(cstr list) MeasureSpotsParameters
        +maximumObjectSizePx(int32_t) MeasureSpotsParameters
        +prefix(cstr) MeasureSpotsParameters
    }

    class RoundingMode {
        <<enumeration>>
        Nearest
        TowardZero
        Floor
        Ceil
    }

    class OverflowMode {
        <<enumeration>>
        Saturate
        Error
    }

    class segmentFactories {
        <<free functions>>
        +makeConnectedComponents(ConnectedComponentsParameters) OperationPtr
        +makeLocalMaxima(LocalMaximaParameters) OperationPtr
        +makeContourExtraction(ContourParameters) OperationPtr
        +makeWatershed(WatershedParameters) OperationPtr
        +makeTissueDetect(TissueDetectParameters) OperationPtr
        +makeMultiresolutionSegmentation(MultiresolutionParameters) OperationPtr
        +makeRefineObjects(RefineObjectsParameters) OperationPtr
    }

    class Connectivity {
        <<enumeration>>
        FourConnected
        EightConnected
    }

    class ConnectedComponentsParameters {
        <<ThreadCompatible>>
        +connectivity(Connectivity) ConnectedComponentsParameters
        +minimumAreaPx(int64_t) ConnectedComponentsParameters
        +maximumAreaPx(int64_t) ConnectedComponentsParameters
        +extractHoles(bool) ConnectedComponentsParameters
        +measurements(MeasurementSelection) ConnectedComponentsParameters
        +targetLayer(cstr) ConnectedComponentsParameters
    }

    class LocalMaximaParameters {
        <<ThreadCompatible>>
        +minimumDistancePx(int32_t) LocalMaximaParameters
        +minimumValue(double) LocalMaximaParameters
        +measurements(MeasurementSelection) LocalMaximaParameters
        +targetLayer(cstr) LocalMaximaParameters
    }

    class ContourParameters {
        <<ThreadCompatible>>
        +includeHoles(bool) ContourParameters
        +valueMode(ValueMode) ContourParameters
        +valueMeasurement(cstr) ContourParameters
        +targetLayer(cstr) ContourParameters
    }

    class ValueMode {
        <<enumeration>>
        Distinct
        Foreground
    }

    class WatershedMarkers {
        <<enumeration>>
        LocalMaxima
        AuxiliaryRaster
    }

    class WatershedUnreached {
        <<enumeration>>
        Fail
        Drop
    }

    class WatershedParameters {
        <<ThreadCompatible>>
        +markers(WatershedMarkers) WatershedParameters
        +auxiliaryName(cstr) WatershedParameters
        +minimumMarkerDistancePx(int32_t) WatershedParameters
        +maximumMarkerSpacingPx(int32_t) WatershedParameters
        +minimumAreaPx(int64_t) WatershedParameters
        +measurements(MeasurementSelection) WatershedParameters
        +unreachedForeground(WatershedUnreached) WatershedParameters
        +targetLayer(cstr) WatershedParameters
    }

    class TissueMode {
        <<enumeration>>
        Brightfield
        Fluorescence
    }

    class TissueThresholdMethod {
        <<enumeration>>
        Triangle
        Fixed
    }

    class TissueDetectParameters {
        <<ThreadCompatible>>
        +mode(TissueMode) TissueDetectParameters
        +thresholdMethod(TissueThresholdMethod) TissueDetectParameters
        +intensityThreshold(double) TissueDetectParameters
        +ignoreZeros(bool) TissueDetectParameters
        +saturationThreshold(double) TissueDetectParameters
        +minimumRegionAreaPx(int64_t) TissueDetectParameters
        +closingRadiusPx(int32_t) TissueDetectParameters
        +targetLayer(cstr) TissueDetectParameters
    }

    class PartitionSource {
        <<enumeration>>
        InternalWatershed
        AuxiliaryRaster
    }

    class MultiresolutionParameters {
        <<ThreadCompatible>>
        +scale(double) MultiresolutionParameters
        +colourWeight(double) MultiresolutionParameters
        +compactnessWeight(double) MultiresolutionParameters
        +bandWeights(const double*, int32_t) MultiresolutionParameters
        +partitionSource(PartitionSource) MultiresolutionParameters
        +auxiliaryName(cstr) MultiresolutionParameters
        +seedScalePx(int32_t) MultiresolutionParameters
        +maximumMarkerSpacingPx(int32_t) MultiresolutionParameters
        +minimumRegionSizePx(int64_t) MultiresolutionParameters
        +measurements(MeasurementSelection) MultiresolutionParameters
        +targetLayer(cstr) MultiresolutionParameters
    }

    class OversizeObjects {
        <<enumeration>>
        Keep
        Drop
        Fail
    }

    class RefineAction {
        <<ThreadCompatible>>
        +select(cstr binding) RefineAction
        +addOperation(cstr name, OperationParameters) RefineAction
        +minimumPieceAreaPx(int64_t) RefineAction
        +maximumNeckRatio(double) RefineAction
    }

    class RefineObjectsParameters {
        <<ThreadCompatible>>
        +auxiliaryName(cstr) RefineObjectsParameters
        +maximumObjectSizePx(int32_t) RefineObjectsParameters
        +oversizeObjects(OversizeObjects) RefineObjectsParameters
        +addAction(RefineAction) RefineObjectsParameters
        +derivedFromEdges(bool) RefineObjectsParameters
        +minimumAreaPx(int64_t) RefineObjectsParameters
        +measurements(MeasurementSelection) RefineObjectsParameters
        +targetLayer(cstr) RefineObjectsParameters
    }

    class calibration {
        <<free functions>>
        +sceneIsCalibrated(shared_ptr~Scene~) bool
        +scenePixelSizeMicrons(shared_ptr~Scene~) double
    }

    class MeasurementKind {
        <<enumeration>>
        Area
        Perimeter
        Centroid
        BoundingBox
        IntensityMean
        IntensityStdDev
        IntensityMin
        IntensityMax
        Shape
        PlaneMean
        IntensityIntegrated
    }

    class MeasurementSelection {
        <<ThreadCompatible>>
        +standard() MeasurementSelection
        +geometryOnly() MeasurementSelection
        +add(MeasurementKind) MeasurementSelection
        +addAll() MeasurementSelection
        +contains(MeasurementKind) bool
        +count() int32_t
    }

    registry ..> OperationCatalog : registers every factory
    colourFactories ..> Operation : returns OperationPtr
    filterFactories ..> Operation
    thresholdFactories ..> Operation
    convertFactories ..> Operation
    colourFactories ..> ColourSpace
    thresholdFactories ..> ThresholdDirection
    thresholdFactories ..> AdaptiveMethod
    Operation <|-- HistogramThresholdOperation
    HistogramThresholdOperation <|-- OtsuThresholdOperation
    HistogramThresholdOperation <|-- MultiOtsuThresholdOperation
    HistogramThresholdOperation <|-- PercentileThresholdOperation
    thresholdFactories ..> OtsuThresholdOperation : creates
    thresholdFactories ..> MultiOtsuThresholdOperation : creates
    thresholdFactories ..> PercentileThresholdOperation : creates
    convertFactories ..> RoundingMode
    convertFactories ..> OverflowMode
    segmentFactories ..> Operation
    colourFactories ..> StainVectors
    filterFactories ..> StructuringElement
    filterFactories ..> BlobPolarity
    StructuringElement ..> StructuringShape
    segmentFactories ..> ConnectedComponentsParameters
    segmentFactories ..> LocalMaximaParameters
    segmentFactories ..> ContourParameters
    ContourParameters ..> ValueMode
    fromAuxiliaryFactory ..> Operation
    textureFactories ..> Operation
    textureFactories ..> PixelTextureParameters
    measureFactories ..> Operation
    measureFactories ..> MeasureIntensityParameters
    measureFactories ..> MeasureTextureParameters
    measureFactories ..> MeasureSpotsParameters
    MeasureSpotsParameters ..> BlobPolarity
    MeasureIntensityParameters ..> MeasurementSelection : the intensity kinds and PlaneMean only
    segmentFactories ..> WatershedParameters
    segmentFactories ..> TissueDetectParameters
    segmentFactories ..> MultiresolutionParameters
    segmentFactories ..> RefineObjectsParameters
    MultiresolutionParameters ..> PartitionSource
    RefineObjectsParameters ..> RefineAction : addAction
    RefineObjectsParameters ..> OversizeObjects
    RefineObjectsParameters ..> MeasurementSelection : measured per object
    RefineAction ..> OperationParameters : each chain step is a name and a bag
    MultiresolutionParameters ..> MeasurementSelection : measured per object
    ConnectedComponentsParameters ..> Connectivity
    WatershedParameters ..> WatershedMarkers
    WatershedParameters ..> WatershedUnreached
    ConnectedComponentsParameters ..> MeasurementSelection : measured per object
    LocalMaximaParameters ..> MeasurementSelection : measured per object
    WatershedParameters ..> MeasurementSelection : measured per object
    MeasurementSelection ..> MeasurementKind
    TissueDetectParameters ..> TissueMode
    TissueDetectParameters ..> TissueThresholdMethod
    TissueDetectParameters ..> OperationParameters : targetLayer is setString
    ConnectedComponentsParameters ..> OperationParameters : measurements is a comma-separated string
```

The module is almost entirely free functions, and the single dashed arrow from
`registry` to `OperationCatalog` is its coupling to the rest of the
library, but for the built-in rules of `workspace` reading their parameters
through its internal `detail::BagReader` and computing centroids with its internal
`detail::centroidOf` (06 §6.11).

**What exists so far.** `registry`, `colourFactories` with `ColourSpace` and
`StainVectors`, `filterFactories` with `BlobPolarity`, `BorderMode`, `StructuringShape` and
`StructuringElement`, `thresholdFactories` with `ThresholdDirection` and
`AdaptiveMethod`, `convertFactories` with `RoundingMode` and
`OverflowMode`, `textureFactories` with `PixelTextureParameters`, and
`fromAuxiliaryFactory` are built, in `registry.hpp`, `pixel/colour.hpp`,
`pixel/filter.hpp`, `pixel/threshold.hpp`, `pixel/convert.hpp`, `pixel/texture.hpp` and
`pixel/from_auxiliary.hpp`; `registerPixelOperations()` registers the twenty-eight
`pixel.*` operations, `pixel.math` and `pixel.rescale` among them, which have no
typed factory and are created by name. The Otsu, multi-class Otsu and percentile thresholds share one internal base, `HistogramThresholdOperation` (`src/algorithm/detail/histogram_threshold.hpp`), which owns the per-channel histograms and both passes; each subclass supplies only its rule for the threshold bin (`06-algorithm.md` 6.5).
`segmentFactories` with `Connectivity`, `ValueMode`, `WatershedMarkers`, `WatershedUnreached`,
`PartitionSource`, `OversizeObjects`, `RefineAction` and the eight parameters classes (`RefineAction` is a value held by `RefineObjectsParameters`), in `segment/segment.hpp`, and `MeasurementSelection`,
`MeasurementKind` and `calibration`, in `measure/measure.hpp`, are built too;
`registerSegmentationOperations()` registers the eight `segment.*` operations,
and the catalog closes at thirty-nine (`06-algorithm.md` 6.10). The segmenters that
see intensity take a `MeasurementSelection` and measure their own objects as each
is finished. `measureFactories` with `MeasureIntensityParameters`, in
`measure/measure_intensity.hpp`, `MeasureTextureParameters`, in
`measure/measure_texture.hpp`, and `MeasureSpotsParameters`, in
`measure/measure_spots.hpp`, make the three operations that measure the objects
of another layer, and `registerMeasurementOperations()` registers them
(`06-algorithm.md` 6.8). The three share the walk over those objects, an internal
helper (`src/algorithm/measure/detail/owned_objects.hpp`).
The parameters classes are pimpl'd with the full copy and move set, and a
moved-from one is refused by every setter and factory. `MeasurementSelection`
is pimpl'd too, which is why `standard()`, `geometryOnly()` and `addAll()`,
which allocate, are not `noexcept`. `calibration` is drawn as its own group of
free functions; it takes `shared_ptr~Scene~`, never `ScenePtr`, as D.6.2
explains. `StainVectors` is pimpl'd
with the full copy and move set, holds at most three stains, and stores
vectors as given (`06-algorithm.md` 6.3). `StructuringElement` is pimpl'd with
the same set, holds an odd width and height from 1 to 255 and a mask anchored
at its centre, and is copied into each morphology operation; a moved-from
element reports a size of 0 and is refused by every factory
(`06-algorithm.md` 6.4). `BorderMode` is declared but taken by no factory in
this version, because the framework supplies border context and pixels beyond
the level read as zero; it is drawn unconnected for that reason. Behind the
free functions, each
operation is a private `Operation` class registered through one private
`OperationFactory` implementation that answers every declaration from a
prototype built from default parameters; none of that is public, which is why
it is not drawn.

**The two construction paths are byte-identical, not merely equivalent.**
`makeGaussianBlur(2.0, 0)` and `create("pixel.gaussian_blur", bag)` fill the
same `OperationParameters`, so `then(op)` and `operation(name, bag)` append the
identical spec entry and record identically. A factory that computed a value it
did not put in the bag would break that, and the round-trip conformance test is
what catches it.

**The target layer is a name, never a `LayerId`.** An earlier draft took
`LayerId target` as a constructor argument, which broke the name path
outright: the parameter bag holds only int, double, bool, string and
double-array, so every object-producing operation was unconstructible by the
only route a stage uses. Naming it also lets a recorded configuration replay
against a different workspace, since a `LayerId` is an opaque handle valid in
one store.

---

## D.8 `reporting`

Export only; never depends on `pipeline`, `algorithm` or `workspace`, which is
what keeps a viewer free of OpenCV.

```mermaid
classDiagram
    direction TB

    class ColumnSchema {
        <<ThreadConfined>>
        +standard() ColumnSchema
        +idFormat(IdFormat) ColumnSchema
        +units(UnitPolicy) ColumnSchema
        +includeLayer(bool) ColumnSchema
        +includeStage(bool) ColumnSchema
        +includeLabel(bool) ColumnSchema
        +labelPolicy(LabelPolicy) ColumnSchema
        +includeBoundingBox(bool) ColumnSchema
        +includeGeometryWkt(bool) ColumnSchema
        +includeParent(bool) ColumnSchema
        +measurement(cstr name) ColumnSchema
        +assertedMeasurement(cstr stageName, cstr name) ColumnSchema
        +allMeasurements() ColumnSchema
        +toHeaderLine(char* buf, int32_t cap) int32_t
    }

    class IdFormat {
        <<enumeration>>
        TwoColumns
        PackedString
    }

    class UnitPolicy {
        <<enumeration>>
        Calibrated
        PixelsOnly
        BothColumns
    }

    class ExportResult {
        <<ThreadCompatible>>
        +objectsWritten() int64_t
        +bytesWritten() int64_t
        +wasCancelled() bool
    }

    class CsvWriter {
        <<ThreadConfined>>
        +CsvWriter(cstr path)
        +schema(ColumnSchema) CsvWriter
        +delimiter(char) CsvWriter
        +provenanceHeader(bool) CsvWriter
        +slideId(cstr) CsvWriter
        +write(Store, ObjectQuery) ExportResult
        +write(Store, ObjectQuery, ProgressObserver*, CancellationToken) ExportResult
    }

    class ParquetWriter {
        <<ThreadConfined>>
        +ParquetWriter(cstr path)
        +schema(ColumnSchema) ParquetWriter
        +compression(ParquetCompression) ParquetWriter
        +rowGroupSize(int64_t) ParquetWriter
        +write(Store, ObjectQuery) ExportResult
    }

    class GeoJsonExporter {
        <<ThreadConfined>>
        +GeoJsonExporter(cstr path)
        +schema(ColumnSchema) GeoJsonExporter
        +slideId(cstr) GeoJsonExporter
        +quPathCompatible(bool) GeoJsonExporter
        +coordinatePrecision(int32_t) GeoJsonExporter
        +write(Store, ObjectQuery) ExportResult
    }

    class RasterTiffWriter {
        <<ThreadConfined>>
        +RasterTiffWriter(cstr path)
        +compression(RasterCompression) RasterTiffWriter
        +resolution(double micronsPerPixel) RasterTiffWriter
        +name(cstr) RasterTiffWriter
        +write(TileRasterSource, Rect64 regionLevel0, double scale, ProgressObserver*, CancellationToken) ExportResult
    }

    class TileRasterSource {
        <<core module>>
    }

    class ObjectArray {
        <<ThreadCompatible>>
        +count() int64_t
        +at(int64_t) ObjectRecord
    }

    class ScoreSummary {
        <<ThreadCompatible>>
        +fromCounts(perBin, bins, unclassified, positiveFrom, minimumCells) ScoreSummary
        +binCount(int32_t bin) int64_t
        +cells() int64_t
        +unclassified() int64_t
        +positive() int64_t
        +scored() bool
        +positivity() double
        +hScore() double
        +allred() double
        +classifier() cstr
        +classMeasurement() cstr
        +toJson(char* buf, int32_t cap) int32_t
    }

    class reportingFunctions {
        <<free functions>>
        +materialise(Store, ObjectQuery, int64_t maxObjects) ObjectArrayPtr
        +makeLabelMaskSource(Store, ObjectQuery) TileRasterSourcePtr
        +scoreSummary(Store, ObjectQuery, StageId, int32_t bins, int32_t positiveFrom) ScoreSummary
    }

    class GeoJsonWriter {
        <<core module>>
    }
    class Store {
        <<storage module>>
    }
    class ObjectQuery {
        <<core module>>
    }

    CsvWriter o-- ColumnSchema
    ParquetWriter o-- ColumnSchema
    GeoJsonExporter o-- ColumnSchema
    ColumnSchema ..> IdFormat
    ColumnSchema ..> UnitPolicy
    CsvWriter ..> ExportResult
    ParquetWriter ..> ExportResult
    GeoJsonExporter ..> ExportResult
    RasterTiffWriter ..> ExportResult
    RasterTiffWriter ..> TileRasterSource : one 512 x 512 tile at a time
    reportingFunctions ..> TileRasterSource : a label mask
    CsvWriter ..> Store : streams a Cursor
    ParquetWriter ..> Store
    GeoJsonExporter ..> Store
    CsvWriter ..> ObjectQuery
    ParquetWriter ..> ObjectQuery
    GeoJsonExporter ..> ObjectQuery
    GeoJsonExporter ..> GeoJsonWriter : one emitter in the library
    reportingFunctions ..> ObjectArray : the only materialising call
    reportingFunctions ..> Store
    reportingFunctions ..> ScoreSummary : one aggregate pass
```

Four writers with the same shape, because three rules hold for all of them:
every export takes an `ObjectQuery` and streams through a `Cursor`, provenance
travels with it, and every label is marked standard or workspace-local so a
consumer can tell which are portable.

`materialise` is the one call in the library that brings objects into memory
as a set, and it is deliberately awkward: it demands a filter, demands an
explicit cap, and throws rather than truncating. UR-RES-6's acceptance
criterion is that *the API offers no call that materialises an unfiltered
stage*, so there is no overload without `maxObjects`.

`RasterTiffWriter` and `makeLabelMaskSource` need no SlideIO library call, so
they stay here, in the data library. What builds or reads a SlideIO scene —
`rasteriseLabels` and `MaskWriter` — is in the engine's `masks` module (D.8.1),
because SlideIO's DLLs embed OpenCV (`07-reporting.md` 7.6).

### D.8.1 `masks`

Engine module; depends on `core`, `config`, `storage`, `reporting` and SlideIO,
never on `pipeline`, `algorithm` or `workspace`.

```mermaid
classDiagram
    direction TB

    class MaskWriter {
        <<ThreadConfined>>
        +MaskWriter(cstr path)
        +compression(RasterCompression) MaskWriter
        +resolution(double micronsPerPixel) MaskWriter
        +name(cstr) MaskWriter
        +write(shared_ptr~Scene~, ProgressObserver*, CancellationToken) ExportResult
    }

    class masksFunctions {
        <<free functions>>
        +rasteriseLabels(Store, ObjectQuery, Rect64 regionLevel0) shared_ptr~Scene~
        +makeSceneRasterSource(shared_ptr~Scene~, int32_t channel) TileRasterSourcePtr
        +makeSceneRasterSource(shared_ptr~Scene~, int32_t channel, double level0Scale) TileRasterSourcePtr
    }

    class RasterTiffWriter {
        <<reporting module>>
    }
    class makeLabelMaskSource {
        <<reporting module>>
    }
    class Scene {
        <<SlideIO>>
    }

    MaskWriter ..> RasterTiffWriter : writes the scene at scale 1
    MaskWriter ..> Scene : readResampledBlock per tile
    masksFunctions ..> makeLabelMaskSource : one source per read
    masksFunctions ..> Scene : slideio::makeScene, and block reads of a bound image
```

`makeSceneRasterSource` is the opposite direction (UR-RES-21): it presents one
channel of an image file as a one-plane `TileRasterSource`, so a run can bind the
file as an auxiliary raster. `level0Scale`, 1 or more, is the number of level-0
pixels one image pixel spans. A read must fall on a level of the image, nothing is
resampled, pixels outside the image read as 0, and z and time are 0. It is
ThreadSafe. The import of a label mask is its user (`04-workspace.md` 4.4).

`MaskWriter::write` takes a SlideIO scene rather than a `Pipeline`, so `masks`
needs no `pipeline` dependency while still persisting a lazy pipeline scene from
`Pipeline::asScene()`.

---

## D.9 Who implements `core`'s interfaces

The architecture in one drawing. `core` declares nine abstractions and
implements three of them.

```mermaid
classDiagram
    direction TB

    class ObjectSink {
        <<core, interface>>
    }
    class EdgeSink {
        <<core, interface>>
    }
    class AnnotationSink {
        <<core, interface>>
    }
    class ObjectSource {
        <<core, interface>>
    }
    class Cursor {
        <<core, interface>>
    }
    class MemoryBudget {
        <<core, interface>>
    }
    class TileMaskSource {
        <<core, interface>>
    }
    class TileRasterSource {
        <<core, interface>>
    }
    class RasterSink {
        <<core, interface>>
    }

    class ObjectWriter {
        <<storage>>
    }
    class EdgeWriter {
        <<storage>>
    }
    class AnnotationWriter {
        <<storage>>
    }
    class RasterWriter {
        <<storage>>
    }
    class ObjectStore {
        <<storage>>
    }
    class queryCursor {
        <<storage, internal — 03 names no class>>
    }
    class budgetImpl {
        <<core, internal — returned by makeMemoryBudget>>
    }
    class layerMaskImpl {
        <<core, internal — returned by makeLayerMaskSource>>
    }
    class layerRasterImpl {
        <<core, internal — returned by makeLayerRasterSource>>
    }
    class filteredSourceImpl {
        <<core, internal — returned by makeFilteredObjectSource>>
    }

    class Operation {
        <<algorithm, via pipeline>>
    }
    class StageRunner {
        <<workspace>>
    }
    class CsvWriter {
        <<reporting>>
    }

    ObjectSink <|.. ObjectWriter
    EdgeSink <|.. EdgeWriter
    AnnotationSink <|.. AnnotationWriter
    RasterSink <|.. RasterWriter
    ObjectSource <|.. ObjectStore
    Cursor <|.. queryCursor
    MemoryBudget <|.. budgetImpl
    TileMaskSource <|.. layerMaskImpl
    TileRasterSource <|.. layerRasterImpl
    TileRasterSource <|.. sceneRasterImpl
    ObjectSource <|.. filteredSourceImpl
    layerMaskImpl ..> ObjectSource : queries per tile
    layerRasterImpl ..> ObjectSource : queries per tile
    filteredSourceImpl ..> ObjectSource : merges its filter into every query

    Operation ..> ObjectSink : emits through
    Operation ..> EdgeSink : asserts through
    Operation ..> AnnotationSink : classifies through
    Operation ..> ObjectSource : reads earlier stages
    StageRunner ..> ObjectWriter : supplies the concrete one
    StageRunner ..> EdgeWriter
    StageRunner ..> AnnotationWriter
    StageRunner ..> RasterWriter
    StageRunner ..> MemoryBudget : one instance for both sides
    StageRunner ..> TileMaskSource : binds the restriction
    StageRunner ..> TileRasterSource : binds the coarse input, or an imported mask
    CsvWriter ..> Cursor : streams
```

Read the two halves separately. On the left, `algorithm` talks only to the
abstractions: an operation emits into an `ObjectSink`, asserts containment
through an `EdgeSink`, classifies through an `AnnotationSink` and reads through
an `ObjectSource`, and never sees a transaction, a batch or SQLite. On the right, `storage` provides almost all the implementations, so
decision 6's batching and journal atomicity exist in exactly one place that no
algorithm author can bypass.

`StageRunner` is the join: it is the component that knows both sides, obtains
the concrete writers for its own `StageId`, and hands them to a `Pipeline` that
knows them only as interfaces.

Two abstractions are implemented in `core` itself, and only one of them is
interesting. `makeMemoryBudget` returns a budget that is counters and a
ceiling, needing nothing any other module owns — there was never anywhere else
for it to go.

`makeFilteredObjectSource` is the third `core` implementation of an
`ObjectSource`-shaped idea, and it is a decorator rather than a producer: it
wraps any `ObjectSource` and merges one fixed `ObjectQuery` into every query
made of it, so `makeLayerRasterSource` over it rasterises only the selected
objects. `StageRunner` binds a layer read through a query with it, and
reporting's label mask delegates its merge to it (`01-core.md` 1.9,
`07-reporting.md` 7.6).

`TileMaskSource` and `TileRasterSource` are the ones where the placement had
to be argued,
and the exception is principled rather than convenient. `makeLayerMaskSource`
is written entirely against `ObjectSource`, `ObjectQuery` and the rasteriser of
`01-core.md` 1.17 — all `core` — so placing it in `storage` would add a
dependency it does not have and would put a restriction out of reach of any
caller holding an `ObjectSource` that is not a store. It is the same argument
that keeps `ObjectQuery` in `core`, applied one level up: the thing that
*consumes* the abstractions can live beside them when it needs nothing else.

---

## D.10 `run`

Engine module (SDS 09); depends on `core`, `config`, `pipeline`, `storage`,
`reporting`, `workspace` and `masks`, never on `algorithm`.

```mermaid
classDiagram
    direction TB

    class PipelineFile {
        <<ThreadConfined>>
        +fromJson(cstr)$ PipelineFile
        +load(cstr path)$ PipelineFile
        +fromWorkspace(Workspace)$ PipelineFile
        +toJson(cstr buffer, int32_t) int32_t
        +require(cstr module) PipelineFile
        +addExport(ExportSpec) PipelineFile
        +layerName(int32_t) cstr
        +rasterAt(int32_t) RasterDeclaration
        +stageRecord(int32_t) cstr
        +exportAt(int32_t) ExportSpec
        +equals(PipelineFile) bool
    }

    class ExportSpec {
        <<ThreadConfined>>
        +csv(cstr file, cstr layer)$ ExportSpec
        +geoJson(cstr file, cstr layer)$ ExportSpec
        +labelMask(cstr file, cstr layer)$ ExportSpec
        +rasterTiff(cstr file, cstr raster)$ ExportSpec
        +measurement(cstr) ExportSpec
        +kind() ExportKind
        +file() cstr
    }

    class ExportKind {
        <<enumeration>>
        Csv
        GeoJson
        LabelMask
        RasterTiff
    }

    class SlideRun {
        <<ThreadConfined>>
        +SlideRun(PipelineFile, cstr slidePath, int32_t sceneIndex, cstr workspacePath, cstr exportDirectory, Configuration)
        +progress(ProgressObserver*) SlideRun
        +cancellation(CancellationToken) SlideRun
        +slideId(cstr) SlideRun
        +pixelSizeMicrons(double) SlideRun
        +useSlidePixelSize() SlideRun
        +importPath(cstr stage, cstr path) SlideRun
        +run() SlideRunResult
    }

    class SlideRunResult {
        <<ThreadCompatible>>
        +stageName(int32_t) cstr
        +stageRan(int32_t) bool
        +stageObjectsWritten(int32_t) int64_t
        +stageTruncatedObjects(int32_t) int64_t
        +stageDroppedPixels(int32_t) int64_t
        +stageRemovedObjects(int32_t) int64_t
        +stageKeptWholeObjects(int32_t) int64_t
        +stageOversizeObjects(int32_t) int64_t
        +stageObjectsImported(int32_t) int64_t
        +stageObjectsAnnotated(int32_t) int64_t
        +stageObjectsSkipped(int32_t) int64_t
        +exportFile(int32_t) cstr
        +exportBytes(int32_t) int64_t
    }

    class Workspace {
        <<workspace module>>
    }
    class StageRunner {
        <<workspace module>>
    }
    class OperationCatalog {
        <<pipeline module>>
    }
    class CsvWriter {
        <<reporting module>>
    }
    class GeoJsonExporter {
        <<reporting module>>
    }
    class RasterTiffWriter {
        <<reporting module>>
    }
    class MaskWriter {
        <<masks module>>
    }

    PipelineFile "1" *-- "*" ExportSpec
    ExportSpec --> ExportKind
    SlideRun *-- PipelineFile : a copy
    SlideRun ..> SlideRunResult : returns
    SlideRun ..> OperationCatalog : validates every operation first
    SlideRun ..> Workspace : openReadOnly to check the binding, then open or create
    SlideRun ..> StageRunner : one per stage that is not current
    SlideRun ..> CsvWriter : csv
    SlideRun ..> GeoJsonExporter : geojson
    SlideRun ..> MaskWriter : labelMask, over rasteriseLabels
    SlideRun ..> RasterTiffWriter : rasterTiff, over sourceFor
```

The file is a value: it names no slide, so one file runs unchanged over many
slides. An import stage in it names a file to import, which `importPath` replaces
for one run. `SlideRun` holds the slide, scene, workspace and export directory, and
is the only class here that touches a store. Every writer it calls owns the
`<file>.partial` and rename protocol, which is what makes an export atomic.
