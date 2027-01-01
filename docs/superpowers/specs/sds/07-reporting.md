# SDS 07 — `reporting`

**Module:** `reporting` · **Library:** `slideio-processor-data` · **Depends on:** `core`, `config`, `storage`

Export only. Never depends on `pipeline`, `algorithm` or `workspace`, which is
what lets a viewer link it without loading OpenCV (design 5.1).

Conventions in [00-conventions.md](00-conventions.md).

---

## 7.1 Shared rules

Three rules hold for every writer in this module, and they are the reason the
interfaces look alike:

1. **Query-driven.** Every export takes an `ObjectQuery` and streams through a
   `Cursor`. Nothing here materialises a result set — UR-RES-6 permits
   materialisation only as an explicit, filter-bounded call, and exporting ten
   million objects must stay within the memory ceiling (UR-RES-8).
2. **Provenance travels.** Every export carries the source slide identifier,
   scene index, library version and per-stage configuration, recoverable from
   the store alone without the code that produced it (UR-RES-11).
3. **Labels and layers are marked.** Every export names the object's layer and
   marks each label as standard or workspace-local, so a consumer can tell
   which labels are portable between workspaces (UR-RES-15, UR-RES-18). An
   object may carry several labels — the producing stage's and any a later
   stage asserted (`03-storage.md` 3.7) — and every export carries the whole
   effective set, in the fixed order that store defines, so two exports of an
   unchanged store compare equal byte for byte (UR-QA-3).

All four writers are ThreadConfined and report progress and cancellation
through `core`'s mechanisms.

## 7.2 Column schema — `reporting/column_schema.hpp`

```cpp
enum class IdFormat : int32_t {
    TwoColumns,    // layer_id, anchor_id  (default)
    PackedString   // single object_id column, ObjectId::toString() form
};

enum class LabelPolicy : int32_t {
    EffectiveSet,   // every label, ';'-separated, plus a local-flag list (default)
    ProducerOnly    // the producing stage's label alone
};

enum class UnitPolicy : int32_t {
    Calibrated,       // physical units where available, pixels otherwise
    PixelsOnly,
    BothColumns       // pixel column n and, when held, twin n.um / n.um2
};

class ColumnSchema {
public:
    ColumnSchema();
    static ColumnSchema standard();

    ColumnSchema& idFormat(IdFormat);
    ColumnSchema& units(UnitPolicy);
    ColumnSchema& includeLayer(bool);           // default true
    ColumnSchema& includeStage(bool);           // default true
    ColumnSchema& includeLabel(bool);           // default true
    ColumnSchema& labelPolicy(LabelPolicy);     // default EffectiveSet
    ColumnSchema& includeBoundingBox(bool);     // default true
    ColumnSchema& includeGeometryWkt(bool);     // default false
    ColumnSchema& includeParent(bool);          // default false
    ColumnSchema& measurement(const char* name);
    ColumnSchema& assertedMeasurement(const char* stageName, const char* name);
    ColumnSchema& allMeasurements();

    int32_t columnCount() const noexcept;
    const char* columnNameAt(int32_t index) const;
    int32_t toHeaderLine(char* buffer, int32_t capacity) const;
};
```

**Requirements:** UR-RES-9, UR-RES-15, UR-SEG-6, decision 8.

`IdFormat::TwoColumns` is the default because object identifiers are composite
— `(layer_id, anchor_id)` — following decision 8. Two integer columns load
cleanly into pandas and sort meaningfully; the packed string is available for
consumers that want one opaque key.

`UnitPolicy::Calibrated` falls back to pixels for a scene without resolution
metadata and marks the column accordingly, so a reader can tell "3.2 µm²" from
"3.2 px² and calibration was unavailable" — the distinction UR-SEG-6 requires
be indicated rather than silently collapsed. `BothColumns` avoids the question
entirely and is the safer choice for published results.

`includeParent(true)` costs one edge lookup per object and is off by default,
since the parent relation is a separate edge record (UR-RES-5) rather than a
column on the object.

**One row per object, even when an object has several labels.** `EffectiveSet`
puts the whole set in a single delimited column rather than emitting one row
per label, because every other column here is per-object: a row-per-label
export would multiply measurements and geometry across rows, break any join on
the object identifier, and silently change what a row count means. The
delimiter costs the consumer a split; the alternative costs them a correct
aggregate. `ProducerOnly` exists for consumers whose schema is fixed at one
class per object, and it is honest about what it drops — the producing stage's
label, which is the only one those tools were ever receiving.

**Column names, exact and in this order** (reporting plan A, decision 4). Every
column is optional except the identifier.

| Setting | Columns | Cell |
|---|---|---|
| `IdFormat::TwoColumns` | `layer_id`, `anchor_id` | decimal `LayerId` value; decimal `ObjectId::anchorPacked()` |
| `IdFormat::PackedString` | `object_id` | `ObjectId::toString()` |
| `includeLayer` | `layer` | the layer name |
| `includeStage` | `stage` | the stage name; empty for an object with no stage (imported) |
| `includeLabel`, `EffectiveSet` | `labels`, `labels_local` | the effective set (SDS 03 §3.7 order) joined with `;`; the parallel list of `1` (not a standard label) or `0` |
| `includeLabel`, `ProducerOnly` | `label`, `label_local` | the row label alone, and its flag |
| `includeBoundingBox` | `bbox_x`, `bbox_y`, `bbox_width`, `bbox_height` | `ObjectRecord::boundingBox()`, level 0, half-open |
| `includeGeometryWkt` | `geometry_wkt` | WKT in level-0 integer coordinates (below) |
| `includeParent`, TwoColumns | `parent_layer_id`, `parent_anchor_id` | from `EdgeStore::parentOf`; empty without a parent |
| `includeParent`, Packed | `parent_id` | the same, as `ObjectId::toString()` |

Inside a label name `\` is written `\\` and `;` is written `\;`, so a name
holding the separator splits back unambiguously. A label is flagged `1` when its
`VocabularyRegistry::origin()` is not `Standard` (workspace-local or registered
by an import): such a label does not carry over to another workspace. An object
with no label has empty label cells.

The WKT is `POLYGON((outer),(hole),…)` for one outer ring and
`MULTIPOLYGON(((outer),(hole),…),…)` for several; rings are closed by
repeating the first point. Each hole joins the first outer ring, in ring order,
that contains the hole's first vertex by an even-odd test on that ring alone.
A hole inside no outer ring (a degenerate polygon) joins the nearest outer ring
before it in ring order. An empty polygon is `POLYGON EMPTY`.

**Measurements and units** (decision 5, UR-SEG-6). Storage keeps each
measurement in pixels under its base name and, when the scene was calibrated, a
twin under the base name followed by `.um` or `.um2`.

- `measurement(name)` adds base names in call order; a name added twice, one
  ending in `.um` or `.um2`, or one equal to any fixed column name in the table
  above (whether or not that column is included) is `InvalidArgumentError`, so a
  header never holds two columns of one name.
- `allMeasurements()` adds, when a writer starts, every store measurement base
  name, in ascending byte order, after the explicit names and without
  duplicates. A name ending in `.um` or `.um2` is a twin, reached through its
  base; a row twin whose base the store's name list lacks (an importer may write
  `len.um` alone) counts as that base, so the unit policy still gives it its
  column (final review, reporting plan B). In a table (`CsvWriter`) a name equal
  to a fixed column name is skipped; `GeoJsonExporter`, whose measurements are a
  nested object, keeps it (§7.5). Open edge cases (`docs/project.md`,
  reporting plan B): a baseless pair `n.um` + `n.um2` writes only `n.um2`;
  under `PixelsOnly` a baseless twin gives an empty `n` column (CSV) or no key
  (GeoJSON), hiding its value; and CSV skips a baseless twin whose base is a
  fixed column name (`layer.um2` alone). Storage
  lists the names with `ObjectStore::measurementNameCount/At` (SDS 03). That
  list is shared with assertions (reporting plan B, ruling C): a name that only
  later stages assert also appears as a row column, empty in every row; its
  values are in the stage-qualified columns (below). Telling the two apart
  would need a scan of every row measurement per name, since `measurements` has
  no index by name.
- Per base name `n`: `PixelsOnly` writes column `n`. `Calibrated` writes one
  column, named after the twin when the store holds that twin name (so the
  header says which unit it holds) and `n` with the pixel value otherwise. For a
  row column, a twin name that some stage asserts (it is in
  `AnnotationStore::assertedMeasurementColumnCount/At`) is not used: the name
  list is shared, so no row may hold it, and an empty twin column would hide the
  rows' values. `Calibrated` then writes `n` with the rows' pixel values. When
  rows do hold that twin too, `Calibrated` shows pixels rather than µm; no row
  value is lost, and `BothColumns` gives both. Stage-qualified columns are
  unaffected: a stage's own twins resolve per stage (below).
  `BothColumns` writes `n` and, when the store holds a twin name, the twin
  column too.
- A value an object lacks is an empty cell. Values are written as `%.17g` in the
  C locale, so they round-trip. Non-finite values are spelled explicitly, the
  same on every platform: NaN as `nan`, +Inf as `inf`, -Inf as `-inf`, which
  pandas parses.

**Later-stage (asserted) measurements** (reporting plan B, decision 9; user
decision 2026-11-21). A measurement a later stage asserted on an object
(`AnnotationStore`, SDS 03 §3.7) is exported in a stage-qualified column named
`<stage name>/<name>`, the stage name from `StageStateReader`, so two stages
asserting one name give two columns and a row value never hides an asserted one.

- `assertedMeasurement(stageName, name)` adds one stage's base name, in call
  order together with `measurement()`'s. A null or empty stage name or name, a
  name ending in `.um` or `.um2`, or a pair added twice is `InvalidArgumentError`.
  The stage name is looked up per store when a writer starts; a stage the store
  lacks gives a column that is empty in every row.
- `allMeasurements()` adds, after the row columns, every `(stage, base name)`
  pair the store's assertions hold (a twin a stage asserts without its base
  counts as that base, so its value still has a column), in the order of
  `AnnotationStore::assertedMeasurementColumnCount/At` (stage id, then name),
  without duplicates. The listing includes assertions whatever their
  visibility, so the columns do not depend on stage status; the cells do.
- The unit policy applies per stage exactly as it does per row: a stage's `n`
  and `n.um`/`n.um2` assertions are base and twin. `Calibrated` writes
  `<stage>/n.um2` (or `.um`) when that stage asserts the twin, `BothColumns`
  writes both, `PixelsOnly` writes `<stage>/n`.
- Per object, a writer reads the visible asserted measurements once
  (`assertedMeasurementCount`, `assertedMeasurementAt`, `measurementAssertedBy`)
  and serves every asserted column from them. A column the object lacks, or
  whose assertion is not visible (the asserting stage is not `Complete`), is an
  empty cell (CSV) or an absent key (GeoJSON).
- **Name clashes.** A resolved column name equal to another column's — for
  example a row measurement literally named `ki67/positive_fraction` beside
  that stage's assertion — is `InvalidArgumentError` at `write()`, after
  resolution and before any file is created. The message carries no name.

The resolved column list marks each asserted column with its own kind,
carrying the asserting stage id (invalid for a stage the store lacks) and the
store name to read.

`columnCount()` and `columnNameAt()` report the fixed columns and the explicit
names (an asserted one as `<stageName>/<name>`) as `PixelsOnly` would. The full list, with twins and the
`allMeasurements()` expansion, is resolved per store by the internal
`detail::resolveColumns(const ColumnSchema&, Store&)` (`src/reporting/detail/columns.hpp`;
it takes a non-const `Store` because `Store::objects()` is non-const), which
every writer uses.

## 7.3 CSV — `reporting/csv_writer.hpp`

`ExportResult` lives in its own header, `reporting/export_result.hpp`, because
every writer returns it (reporting plan A, decision 2):

```cpp
class ExportResult {
public:
    ExportResult(int64_t objectsWritten, int64_t bytesWritten,
                 bool wasCancelled) noexcept;
    int64_t objectsWritten() const noexcept;
    int64_t bytesWritten() const noexcept;
    bool    wasCancelled() const noexcept;
};
```

`ExportResult` is a plain value type with its fields inline (no pimpl): adding a
field later is an ABI change.

```cpp
class CsvWriter {
public:
    explicit CsvWriter(const char* path);
    ~CsvWriter();

    CsvWriter& schema(const ColumnSchema&);
    CsvWriter& delimiter(char);                      // default ','
    CsvWriter& provenanceHeader(bool);               // default true, '#' lines
    CsvWriter& slideId(const char* id);              // default null: the store's slide id

    ExportResult write(Store&, const ObjectQuery&);
    ExportResult write(Store&, const ObjectQuery&,
                       ProgressObserver*, const CancellationToken&);
};
```

**Requirements:** UR-RES-9, UR-RES-11, UR-RES-15, UR-RES-18, UR-SEG-6, UR-QA-3.

One row per object, driven by the same query mechanism as `UR-RES-2`'s cursors.
The acceptance criterion is that the file loads in pandas with the documented
column schema, so the provenance header uses `#` comment lines that
`pandas.read_csv(comment='#')` skips by default rather than a separate sidecar
file.

**Format** (decision 6). RFC 4180: a field or header name holding the
delimiter, `"`, CR, LF or `#` is quoted, with `"` doubled. `#` is quoted because
`pandas.read_csv(comment='#')` cuts a line at an unquoted `#`, so a name such as
`Tumour #2` would otherwise truncate the row. Lines end in `\n`; the file is
UTF-8 without a BOM. The header line comes first, after any provenance lines.
`delimiter(c)` refuses `"`, CR, LF and `#` with `InvalidArgumentError`; the path
may not be null or empty. One writer per path: two writers on the same path
share `<path>.partial` and must not run at once.

**Provenance** (decision 7, `provenanceHeader(true)`, the default):

```
# slideio-processor export
# slide_id: <slideId>
# scene_index: <n>
# library_version: <v>
# created_at_unix_ms: <n>
# stage: <name> <configuration>
```

The values come from `Store::provenance()`. There is one `stage` line per stage,
in `StageStateReader` order, with the stored configuration JSON; a stage with an
empty configuration has no trailing space. CR and LF in any value are written as
the two characters `\r` and `\n`, so each stays on one line. Nothing else is
written — no export time, random value or address — so two exports of an
unchanged store with the same query and schema are byte-identical (UR-QA-3).

`slide_id` is the id set with `slideId()`; without one (or after `slideId(nullptr)`)
it is the store's slide identifier, which for a workspace is the slide path it
opened. A path may contain identifiers, such as an accession number, a medical
record number, a patient's name or a user name, that count as PHI or personal
data under HIPAA and GDPR. `slideId("study-17")` writes an identifier of the
caller's choosing instead, and `slideId("")` an empty one; the rest of the
provenance travels unchanged (UR-RES-11). `SlideRun` always sets it (SDS 09
§9.3), so no `SlideRun` export carries the path. `provenanceHeader(false)` drops
every provenance line, and with it the provenance UR-RES-11 asks for.

**Writing, progress, cancellation** (decision 8).

- `write(store, q, observer, token)` resolves the columns, takes
  `total = store.objects().count(q)` and streams `store.objects().query(q)` in
  the cursor's order to `<path>.partial`.
- It calls `observer->onProgress("export", fraction, completed, total)` after
  every 1000 objects and once at the end (not repeated when the end falls on a
  multiple of 1000), when an observer is given. The final call comes before the
  file is finished and renamed, so an observer that throws leaves any file at
  `path` untouched.
- It checks `token.isCancelled()` before writing each object. On cancel the
  partial file is removed, any file already at `path` is untouched, and the
  result has `wasCancelled() == true`, the objects written before the check, and
  `bytesWritten() == 0`. The check comes after the cursor yields an object, so an
  empty result, or a cancel that arrives after the last object, completes
  normally.
- On success the partial file is renamed onto `path`, replacing any file there;
  `bytesWritten()` is the final file's size, counted as the bytes were written,
  so nothing can fail once the finished file is in place.
- On any exception the partial file is removed and the exception propagates;
  failures of the file itself are `IoError`, whose messages name the file by its path.
- The two-argument `write` calls the four-argument one with no observer and a
  token never cancelled. `CsvWriter` is ThreadConfined.

## 7.4 Parquet — `reporting/parquet_writer.hpp`

> **Deferred** (user decision 2026-11-21): reporting plan A does not implement
> the Parquet writer; it waits until its dependency is chosen. UR-RES-10 is not
> met until then. The interface below stands as the design.

```cpp
enum class ParquetCompression : int32_t { None, Snappy, Zstd };

class ParquetWriter {
public:
    explicit ParquetWriter(const char* path);
    ~ParquetWriter();

    ParquetWriter& schema(const ColumnSchema&);
    ParquetWriter& compression(ParquetCompression);  // default Zstd
    ParquetWriter& rowGroupSize(int64_t);            // default 100000

    ExportResult write(Store&, const ObjectQuery&);
    ExportResult write(Store&, const ObjectQuery&,
                       ProgressObserver*, const CancellationToken&);
};
```

**Requirements:** UR-RES-10.

The binary columnar format for result sets impractical as CSV — ten million
objects with full measurements is the case UR-RES-10 exists for. Provenance
goes into the Parquet file's key-value metadata rather than comment lines.

Row groups are written as they fill, so peak memory is bounded by
`rowGroupSize` rather than by the result set.

## 7.5 GeoJSON — `reporting/geojson_exporter.hpp`

```cpp
class GeoJsonExporter {
public:
    explicit GeoJsonExporter(const char* path);
    ~GeoJsonExporter();

    GeoJsonExporter& schema(const ColumnSchema&);
    GeoJsonExporter& slideId(const char* id);        // default null: the store's slide id

    ExportResult write(Store&, const ObjectQuery&);
    ExportResult write(Store&, const ObjectQuery&,
                       ProgressObserver*, const CancellationToken&);
};
```

**Requirements:** UR-RES-8, UR-RES-11, UR-RES-15, UR-RES-18, UR-SEG-6, UR-QA-3.

Writes through `core::GeoJsonWriter`, so there is one GeoJSON emitter in the
library. The import side lives in `storage` (decision 3); sharing the codec in
`core` is what keeps that split from meaning two parsers.

Objects exported here must open in QuPath with geometry and measurements
intact, and a QuPath-exported annotation file must import and be usable as a
processing ROI — the round trip is the acceptance criterion (UR-RES-8).

Reporting plan B (decision 3) dropped two setters of the original design:

- `coordinatePrecision` — store coordinates are integers and the writer writes
  them exactly, so there is nothing to round.
- `quPathCompatible` — the writer always emits the QuPath shape:
  `objectType: "detection"` and `classification: {"name": …}`.

The exporter is ThreadConfined and uses pimpl. `<slideio/processor/reporting/reporting.hpp>`
includes it.

**Document.** `GeoJsonWriter`'s FeatureCollection: a top-level `provenance`
object (`Store::provenance()`), then one Feature per object, one per line, in
the cursor's order. Each feature's properties are `objectId`, `parentId` (see
below), `objectType: "detection"`, `layer` (the layer name), `stageId` (for an
object with a producing stage), `classification` (the first label written;
absent without labels), `labels` (an array of `{name, workspaceLocal}`) and
`measurements`. A polygon with one outer ring is a `Polygon`, holes as further
rings; several outer rings make a `MultiPolygon`.

**What the schema means for GeoJSON** (plan B decision 4).

- **Default.** With no `schema()` call the schema is
  `ColumnSchema().allMeasurements().units(UnitPolicy::BothColumns)`. A default
  export carries every finite value an object holds and every visible value a
  later stage asserted on it, including names like the CSV fixed columns
  (`layer`, `labels`) and twins whose base the store lacks (`len.um` alone).
  The exceptions: non-finite values (below), and a base name with both a `.um`
  and a `.um2` twin, of which only `.um2` is read (one twin per base, §7.2).
- **Measurements.** The resolved measurement columns (`detail::resolveColumns`,
  §7.2, with layout `MeasurementsOnly`: no fixed columns, and names like them
  kept) decide which values a feature carries, under their column names:
  `area`, its calibrated twin `area.um2`, and a later stage's assertion
  `<stage>/<name>` (§7.2, plan B decision 9). The exporter builds a per-object
  copy of the record holding only those, in column order, each with its source
  unit. A value the object lacks, or an assertion that is not visible, is an
  absent key. Two resolved columns with the same name are an
  `InvalidArgumentError` at `write`, before the file is created.
- **Labels.** `LabelPolicy::EffectiveSet` writes the whole effective set
  (`AnnotationStore` order); `LabelPolicy::ProducerOnly` writes the row label
  alone, or none. The first label written becomes the `classification`.
- **Parent.** `includeParent(true)` writes `parentId`, the parent through a
  visible parent edge (`EdgeStore::parentOf`), right after `objectId`; a root
  has none.
- **Ignored.** `idFormat`, `includeLayer`, `includeStage`, `includeLabel(false)`,
  `includeBoundingBox` and `includeGeometryWkt`. A feature always carries its
  `objectId`, `layer`, geometry and `labels`.

**Non-finite values** (decision 5). JSON has no NaN or infinity, and the
writer refuses them. A non-finite value is left out of that feature's
`measurements`; the rest of the feature is written.

**Bytes and atomicity** (decision 6). The export runs on the driver the CSV
writer uses (§7.3): the file is written to `<path>.partial` through
`GeoJsonWriter`, then `end()`. `bytesWritten()` is the partial file's size,
taken before the rename, so nothing can throw after it; then the file is
renamed onto `path`. Progress, cancellation and failure behave as in
`CsvWriter`: a cancelled or failed export removes the partial file and leaves
any file at `path` untouched. `GeoJsonWriter`'s own `IoError` messages already name the output file by its
role (`GeoJsonWriter: <step> failed for the output file`); the exporter still
replaces them with its own (`cannot create the output file`, `writing the output
file failed`), which name the output file by its path.

**Provenance and PHI** (decision 7). `provenance.slideId` is the id set with
`slideId()`, as for `CsvWriter` (§7.3); without one it is the store's slide
identifier, which for a workspace is the slide path. A path may contain
identifiers, such as an accession number, a medical record number, a patient's
name or a user name, that count as PHI or personal data under HIPAA and GDPR;
`SlideRun` sets the id, so its exports carry no path (SDS 09 §9.3). Nothing else in the document varies between runs, so two
exports of an unchanged store with the same query and schema are byte-identical
(UR-QA-3).

**Layers and parents on re-import.** The layer and parent id accompany each
feature so a hierarchy can round-trip through interchange rather than survive
only inside the store (UR-RES-15). Today `storage::GeoJsonImporter` imports
every feature into one target layer, with geometry, classification and
measurements; restoring layers by name and parent edges from `parentId` is an
open follow-up, a layered import mode in `storage` (`docs/project.md`,
reporting plan B; user decision 2026-11-21).

Export streams. Ten million objects stay within the memory ceiling.

## 7.6 Mask rasters — `reporting/raster_tiff_writer.hpp`, `reporting/label_mask.hpp` and the `masks` engine module

Reporting plan C (user decisions 2026-11-21) splits mask export across the two
libraries. What needs no SlideIO library call lives here, in the data library;
what builds or reads a SlideIO scene lives in the engine's `masks` module.

```cpp
// reporting/raster_tiff_writer.hpp — data library
class RasterTiffWriter {
public:
    explicit RasterTiffWriter(const char* path);
    ~RasterTiffWriter();

    RasterTiffWriter& compression(RasterCompression);       // default Deflate
    RasterTiffWriter& resolution(double micronsPerPixel);   // 0 = unknown (default)
    RasterTiffWriter& name(const char*);                    // default empty

    ExportResult write(TileRasterSource& source, const Rect64& regionLevel0, double scale,
                       ProgressObserver*, const CancellationToken&);
};

// reporting/label_mask.hpp — data library
TileRasterSourcePtr makeLabelMaskSource(Store&, const ObjectQuery&);

// masks/label_scene.hpp — engine library
std::shared_ptr<slideio::Scene> rasteriseLabels(Store&, const ObjectQuery&,
                                                const Rect64& regionLevel0);

// masks/mask_writer.hpp — engine library
class MaskWriter {
public:
    explicit MaskWriter(const char* path);
    ~MaskWriter();

    MaskWriter& compression(RasterCompression);       // default Deflate
    MaskWriter& resolution(double micronsPerPixel);   // default: the scene's own
    MaskWriter& name(const char*);                    // default empty

    ExportResult write(std::shared_ptr<slideio::Scene>,
                       ProgressObserver*, const CancellationToken&);
};
```

**Requirements:** UR-RES-7, UR-QA-3.

UR-RES-7 offers two forms and both are provided: `rasteriseLabels` returns a
scene readable at any resolution, and `MaskWriter` persists a label mask or a
processing map — `rasteriseLabels`' scene, or a lazy `pipeline` scene from
`Pipeline::asScene()` — as a lossless pyramidal OME-TIFF. Converting
whole-slide image files is not its purpose; that stays with slideio-converter
(7.8). The acceptance criterion is that a written mask reopens in SlideIO
with the expected levels and dimensions; the `masks` tests open every file they
write through SlideIO's `OMETIFF` driver. Name the file `*.ome.tif`: Bio-Formats
and QuPath read the OME-XML, and with it the levels and the pixel size, only for
that extension.

**`RasterTiffWriter`** rasterises `regionLevel0` at `scale` (level-0 pixels per
output pixel, at least 1) by asking the source for each 512×512 output tile, and
writes the result with `storage`'s writer in its opt-in OME-TIFF layout
(`03-storage.md` 3.8): page 0 is full resolution, the reduced levels — each half
the one before, until both sides are at most 512 — are its SubIFDs, and page 0's
ImageDescription is minimal OME-XML with the caller's `name()` and, when set,
the pixel size in µm; a `name()` that is not well-formed UTF-8 is refused
(`InvalidArgumentError`) when it is set, so no file can carry it. With more
than one plane a `Channel` element gives their `SamplesPerPixel`, as
Bio-Formats expects. No path or other identifier is written. Compression is
None, LZW or Deflate: lossless only. Reduced levels follow storage's rules —
integer types take the top-left sample of each 2×2 block, floating types the
mean of the samples that are not NaN — so a label value is never blended. The
OME layout holds Byte, Int8, UInt16, Int16, Int32, Float32 and Float64; any
other type, an empty region or a scale below 1 is refused before a file is
created. The file is written to `<path>.partial` and renamed only when
complete; progress is per tile, stage `"raster export"`, and cancellation
leaves no file. Two writes of the same source with the same settings are
byte-identical (UR-QA-3).

**`makeLabelMaskSource`** is a one-plane `Int32` source. For each tile it
queries the store with the caller's query plus the tile's extent and rasterises
the admitted objects conservatively, with `core`'s layer rasteriser.

**`rasteriseLabels`** wraps that source in a scene with `slideio::makeScene`.
The scene has one `Int32` channel; its size is the region's in level-0 pixels,
scene pixel (x, y) being level-0 pixel (region.x + x, region.y + y); its
resolution is 0 (unknown). It is lazy: creating it reads nothing, and every
block read queries the store as it is then. It has a single zoom level, because
a resampled read reaches the source with its block size and is rasterised at
that size directly — so every zoom is exact, none is resampled from a finer
raster, and no label value is blended. An output pixel whose centre lies
outside the region reads 0. One whose centre lies inside is rasterised over its
whole footprint, so on a reduced read an edge pixel whose footprint crosses the
region edge can carry the label of an object lying only outside the region; at
full resolution the clip is exact. Reads may overlap: each builds a label source of its own over the ThreadSafe store.

**`MaskWriter`** adapts the scene to a `TileRasterSource` that reads each tile
with `Scene::readResampledBlock` (pixels outside the scene are zero) and writes
it through `RasterTiffWriter` at scale 1 over the whole scene, so the file's
layout, compression, determinism and cancellation are `RasterTiffWriter`'s.
Every channel must share one type the OME layout holds: a null scene or
channels of differing types are `InvalidArgumentError`, an unsupported type
`UnsupportedDataTypeError`, all before a file is created. The pixel size is
`resolution()`'s when set, otherwise the scene's own x resolution converted from
metres to µm when it is greater than 0, otherwise none. `writeExport` (09 §9.3) sets `resolution()` to the workspace's pixel size override when one is stored (for a raster, times the scale it is exported at: its level's, or the raster's own when it is coarser than its level, as a density grid is), so an overridden workspace's TIFF exports carry the override, and leaves it unset otherwise, so the writers behave as above (UR-SEG-6). Only the x resolution is
used: `RasterTiffWriter` takes one pixel size and writes it for both axes, so a
scene with non-square pixels is written as square at its x size. SlideIO failures become
`IoError` with SlideIO's text as the cause; per project decision 2026-11-23 a message may carry the
path and argument values.

**Why the engine, and why not the data library.** `rasteriseLabels` builds a
scene with `slideio::makeScene`, and `MaskWriter` reads one: both call into
SlideIO's DLLs, which embed OpenCV statically. The data library uses SlideIO
for its headers only and must never load OpenCV (design 5.1), so these two live
in the engine's `masks` module, which depends on the data library and SlideIO
and on nothing else in the engine. `write` still takes a scene rather than a
`Pipeline`, so `masks` needs no `pipeline` dependency. Everything that needs no
SlideIO call — the TIFF writer and the label source — stays in the data library,
so an export tool can write label masks without linking the engine.

**Why not slideio-converter.** The converter writes JPEG or JPEG 2000 only, and
a label mask must be lossless: a lossy codec invents label values at every
boundary. The masks are written by `storage`'s own lossless pyramid writer
through `RasterTiffWriter` instead.

**Dropped from the earlier design.** `rasteriseLabels`' `level` parameter: a
store has no level scales of its own, and the scene is readable at any
resolution. `MaskWriter::tileSize`: fixed at 512 by storage's writer.
`MaskWriter::pyramidLevels`: automatic, halving until both sides are at most
512. `MaskCompression::Jpeg`: label masks must be lossless, and
`MaskCompression` is replaced by storage's `RasterCompression`.

**A label mask encodes one label per pixel, and the query chooses which.**
Where the query carries a `label()` filter, the raster encodes membership of
that label: the pixel holds that `LabelId`. Where it does not, the pixel holds
the first label of the object's effective set (`03-storage.md` 3.7) — the
producing stage's row label when it has one — and an object with none reads 0.
Where objects overlap, the smallest `ObjectId` wins, as storage's label source
does. Uncovered pixels are 0. There is no blending rule and no label priority,
because any would be arbitrary once an object can be both `tumour` and `Ki67`.
A caller wanting both asks twice — the scenes are lazy, so an unread second mask
costs nothing but the call.

Effective labels are read through `AnnotationStore`, with storage's own
visibility, not the query's. An object the query admits only because its
`visibility()` is wider than `AnnotationStore`'s — an object of an incomplete
stage, say — has no effective label there and, without a `label()` filter,
rasterises as 0.

## 7.7 Bounded materialisation — `reporting/materialise.hpp`

```cpp
class ObjectArray {
public:
    ~ObjectArray();
    int64_t count() const noexcept;
    const ObjectRecord& at(int64_t index) const;
};
using ObjectArrayPtr = std::shared_ptr<ObjectArray>;

/// Reads a filtered query into memory. Throws InvalidArgumentError if the
/// query is unfiltered, and if the result would exceed maxObjects.
ObjectArrayPtr materialise(Store&, const ObjectQuery&, int64_t maxObjects);
```

**Requirements:** UR-RES-6.

The only call in the library that brings objects into memory as a set, and it
is deliberately awkward: it demands a filter, demands an explicit cap, and
throws rather than truncating.

UR-RES-6's acceptance criterion is that *the API offers no call that
materialises an unfiltered stage* — so `ObjectQuery::isUnfiltered()` is checked
before anything is read, and there is no overload without `maxObjects`.

The refusals (reporting plan A, decision 9) are all `InvalidArgumentError`,
thrown before any record is read: `maxObjects < 1`, `q.isUnfiltered()`, and
`store.objects().count(q) > maxObjects`. Because the count and the cursor are
separate reads, the cap is enforced again while reading. Otherwise every record
is read into the `ObjectArray`, in the cursor's order; `ObjectArray::at` throws
`InvalidArgumentError` out of range. `ObjectArray` and `ObjectArrayPtr` live in
`reporting/materialise.hpp`.

It lives in `reporting` rather than `storage` because it is a convenience for
consumers, not a storage capability, and keeping it out of `storage` means no
internal code path can reach for it by accident.

## 7.7a Scores — `reporting/scores.hpp`

`ScoreSummary` turns the number of cells in each intensity bin into the figures a
pathologist reads: the positivity, the H-score and the Allred score. It holds the
arithmetic only, so that every caller that counts cells scores them the same way.
It reads no store; `scoreSummary` below is what counts the cells of one.

```cpp
class ScoreSummary {   // pimpl, copyable, movable
public:
    ScoreSummary();    // empty: bins() == 0, every score NaN, scored() == false
    static ScoreSummary fromCounts(const int64_t* perBin, int32_t bins,
                                   int64_t unclassified, int32_t positiveFrom,
                                   int32_t minimumCells);

    int32_t bins() const noexcept;
    int32_t positiveFrom() const noexcept;
    int32_t minimumCells() const noexcept;
    int64_t binCount(int32_t bin) const;
    int64_t cells() const noexcept;          // classified: the sum over the bins
    int64_t unclassified() const noexcept;
    int64_t positive() const noexcept;
    bool scored() const noexcept;            // cells() >= minimumCells()
    double positivity() const noexcept;      // NaN when there is none
    double hScore() const noexcept;
    double allred() const noexcept;

    int32_t toJson(char* buffer, int32_t capacity) const;
};
```

`fromCounts` refuses, with `InvalidArgumentError` and a text starting
`ScoreSummary::fromCounts: `: `bins` other than 2 or 4, a null `perBin`, a
negative count (`unclassified` included), `positiveFrom` outside `[1, bins)` and
a negative `minimumCells`. `binCount` refuses a bin outside `[0, bins())` with
`ScoreSummary: bin index out of range`. A moved-from summary reads as the empty
one.

**Formulas.** With `n_b` the count in bin `b`, `N` the sum of `n_b` and
`positive` the sum of `n_b` for `b >= positiveFrom`:

- `positivity = positive / N`, 0 to 1.
- With four bins only, `hScore = sum of b x 100 x n_b / N`, 0 to 300.
- With four bins only, `allred` = proportion score + intensity score, 0 to 8.

| Proportion score | Condition, tested in this order, in integers |
|---|---|
| 0 | `positive == 0` |
| 1 | `100 x positive < N` |
| 2 | `10 x positive <= N` |
| 3 | `3 x positive <= N` |
| 4 | `3 x positive <= 2 x N` |
| 5 | otherwise |

The bands end at 1/100, 1/10, 1/3 and 2/3, as Allred, Harvey, Berardo and Clark 1998
define them: exactly one third scores 3 and exactly two thirds scores 4.

The intensity score is 0 when `positive == 0`. Otherwise it is the mean bin of
the positive cells, rounded half up and clamped to 1 to 3:
`clamp(floor(meanBin + 0.5), 1, 3)`, with `meanBin` the sum of `b x n_b` over the
positive bins divided by `positive`. A mean of 1.5 scores 2.

With `N < minimumCells` the summary is not `scored()`: only `cells`,
`unclassified` and `positive` are numbers. With `N == 0` every score is NaN, even
when `minimumCells` is 0. With two bins `hScore` and `allred` are NaN.

**JSON.** `toJson` follows `AggregateResult::toJson`: it returns the full length,
writes at most `capacity - 1` characters and a terminator, and only measures when
`buffer` is null or `capacity` is 0. The keys, in this order:

| Key | Value | Present |
|---|---|---|
| `bins` | integer | always |
| `positiveFrom` | integer | always |
| `minimumCells` | integer | always |
| `cells` | integer | always |
| `unclassified` | integer | always |
| `counts` | array of `bins` integers | always |
| `positive` | integer | always |
| `positivity` | number | when it is a number |
| `hScore` | number | when it is a number |
| `allred` | number, written as a double (`7.0`) | when it is a number |
| `classifier` | string, the name of the stage `scoreSummary` read | when it is not empty |
| `classMeasurement` | string, the measurement `scoreSummary` read | when it is not empty |

### `scoreSummary`

```cpp
ScoreSummary scoreSummary(Store& store, const ObjectQuery& cells, StageId classes,
                          int32_t bins, int32_t positiveFrom,
                          const char* classMeasurement = "class",
                          const CancellationToken& token = {});
```

It scores any selection of cells. The bin of a cell is the value of
`classMeasurement` that the stage `classes` asserted. Another stage's value, and
the producer's, are not read. The summary's `minimumCells` is 1.

**Provenance.** The summary names its input: `classifier()` is the name of the
stage `classes` and `classMeasurement()` the measurement. Both are copies, so they
outlive the store, and `toJson` writes them. A summary from `fromCounts` or the
default constructor returns `""` for both and writes neither key.

**Counting.** One `aggregate()` pass (SDS 03 §3.13) over the selection, with
`assertedBy(classes)`, the count and a histogram with the edges `0, 1, …, bins`.
The histogram's bins are half open, so a value `v` is in bin `floor(v)` when
`0 <= v < bins`: 1.5 is in bin 1. `unclassified` is the group's count less the
sum over the bins. It therefore holds the cells with no value from that stage and
those with a value below 0 or at or above `bins`.

**Visibility.** The value is read under the selection's `visibility()`. A
classifier that is still `Running` is invisible under `CompletedOnly`, so every
selected cell is then `unclassified` and the summary is not `scored()`. No error
says so. `IncludeInFlight` reads what the classifier has committed so far.

**Refusals.** Before the store is touched, `InvalidArgumentError` with a text
starting `scoreSummary: `: `bins` other than 2 or 4, `positiveFrom` outside
`[1, bins)`, a null or empty `classMeasurement`, and an invalid `classes` id
(`scoreSummary: classes must be a valid stage`). The last one matters because
`assertedBy` reads an invalid id as unset and would score whatever value is
visible. An undeclared `classes` and a
bad selection are `aggregate()`'s refusals, passed through. So are
`CancelledError` for a cancelled token and `IoError` for a closed store.

**The classifier is not checked here.** A store does not know what a stage's rule
asserts, so a `bins` or `classMeasurement` that does not fit the classifier gives
wrong or empty scores without an error. `Workspace::scoreSummary` (SDS 04 §4.1)
knows the stage's declaration: it refuses a mismatch with an
`object.threshold_classes` stage, then calls this function.

**Time.** The budget is one million cells summarised in under 20 s, in a Release
build. Measured once, on 2026-12-28, on a development machine under Windows: a
layer of one million cells took 1.90 s. The test that checks the budget is
disabled by default. To run it:

```
build/bin/Release/slideio_processor_reporting_tests.exe --gtest_also_run_disabled_tests --gtest_filter=ScoreSummaryStore.DISABLED_MillionCellsSummarisedWithinBudget
```

**Requirements:** UR-CLS-2.

## 7.8 What is deliberately absent

| Not here | Where instead | Why |
|---|---|---|
| GeoJSON import | `storage::GeoJsonImporter` | An input, not a report; needs the vocabulary registry for UR-RES-19's policy (decision 3) |
| ROI import | `storage::importRoiPolygon` | Feeds processing, not reporting (UR-IMG-5) |
| Writing WSI formats: general or lossy conversion of whole-slide images | `slideio-converter` | Explicit non-goal in §15. Lossless label masks and processing maps are written here, by `RasterTiffWriter` and `MaskWriter` (7.6) |
| Annotation editing | — | Explicit non-goal in §15; the library imports and exports, it does not edit |
| Report templates, PDF, HTML | — | Not a requirement. UR-RES-9 and UR-RES-10 ask for tables a consumer analyses, not formatted documents |
