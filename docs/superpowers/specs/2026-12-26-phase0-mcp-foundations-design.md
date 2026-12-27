# Phase 0: foundations for an agent-driven (MCP) server

Status: approved 2026-12-26. Phase 0 of `docs/roadmap-mcp.md`. Builds on
the cell-detection design (`2026-12-11-cell-detection-design.md`, object stages and
object rules, not yet built), the pipeline, workspace, storage and run modules as they
stand on `main` at bce5087, and the Python bindings (`slideio-processor-python`).

**Research use only. Not for diagnostic use.**

## 1. Intent

An MCP server, a separate project, lets an agent analyse whole slides by calling
tools. `slideio-processor` is its quantification tool. For an agent to drive the
library it must be able to read what every operation takes and yields, read what a
workspace holds, stop a run and know that it stopped, combine images arithmetically,
bring objects made by other tools into the store, and measure them there. Each of
these is partly present today; this design closes the six gaps so the server can be
written against the library without reading its source.

The user decided (2026-12-26): proceed with phase 0 as listed in the roadmap; ML
inference stays optional and external; phase 0 does not build the object-stage
framework of the cell-detection design, so the geometry-only measure rule waits for
phase 1 (§6.6); import stages may appear in a pipeline file and a whole-slide run,
with a per-run path override per stage (§6.5); a label mask is accepted only when its
size equals the slide's level-0 size or one pyramid level's size exactly, resampling
being a separate feature (§6.5).

## 2. Goals, non-goals, anti-goals

Goals:

- G1. Every registered operation, C++ or Python, describes itself as JSON: metadata and
  a JSON Schema of its parameters with defaults, ranges, enumerations and units.
- G2. A workspace describes itself as JSON: slide, calibration, layers with counts,
  rasters, stages with status and dependencies, measurement names, vocabulary,
  provenance. Readable from a read-only, concurrently written workspace.
- G3. A cancelled stage is recorded as cancelled, distinct from failed, and a failed
  stage records why.
- G4. Pixel arithmetic between planes, a constant or a stored raster; whole-slide
  rescaling; a stored raster brought into the plane chain.
- G5. Objects from GeoJSON or a label-mask image enter a layer as a stage of the
  workspace, so they are stale-tracked, re-runnable and provenance-bearing, and the
  bindings expose it.
- G6. Intensity measurements of an existing layer's objects over any plane chain,
  asserted as annotations, for objects up to a declared size.

Non-goals (this design):

- The MCP server itself, its tool names and transport.
- Object stages and `object.*` rules (cell-detection design §4.1, §4.2, phase 1).
- Aggregates, scoring, spatial queries (phase 1 and 2).
- Measuring objects larger than a tile's halo allows; tissue-level intensity is an
  aggregate (roadmap 1.7), not a per-object measurement.
- Editing or deleting imported objects; re-running the import stage replaces them.

Anti-goals:

- A description that drifts from the parser: a key an operation reads but does not
  declare, or a default that differs, is a test failure, not a documentation bug.
- Any OpenCV type, header or macro in a public header (README, "Libraries").
- A new pixel operation that is not exact under tiling.
- A store format change that an older reader misreads silently.

## 3. Constraints

- Public API conventions: `const char*` in, owned strings out, fill-caller-buffer for
  JSON (`OperationParameters::toJson(char*, int32_t)`), `int32_t` counts and indices,
  binding-friendly throughout (UR-API). No `std::string` in public signatures.
- JSON is rapidjson in the data library and engine, as today.
- Store format: additive changes with a version bump and a migration, as v1 to v2 did.
- One `StageRunner` in `run()` per workspace at a time; the server serialises runs
  and cancels through the token it owns.
- `-Werror` on four compilers; test seams stay behind `SLIDEIO_PROCESSOR_TEST_SEAMS`.
- Paths may appear in messages and summaries (user decision, 2026-11-23).

## 4. What exists, and the gap in each item

| Item | Exists | Gap |
|---|---|---|
| 0.1 catalog | `OperationFactory` reports name, arity, types, halo, correctness reference, complexity, determinism, origin, working-set figures. Python operations snapshot their declared parameter kinds. | No parameter declarations on C++ factories; no JSON form of the catalog. |
| 0.2 summary | `LayerRegistry`, `StageRegistry`, `RasterRegistry`, `ObjectStore::objectCountInLayer`, `measurementNameAt`, `VocabularyRegistry`, `Provenance`, `Workspace::pixelSizeMicrons`. | No one call that assembles them; the bindings expose pieces. |
| 0.3 cancel | `CancellationSource`/`Token` through `SlideRun`, `StageRunner`, `Pipeline`, exports and the Python operation; bindings have `cancel()`. | A cancelled stage is left `Failed`; no outcome text is stored. |
| 0.4 math | Auxiliary rasters bound by name (`Pipeline::auxiliaryRaster`, `StageDefinition::readsRaster`, `readsLayerAsRaster`); `Reduction` and `Histogram64` for whole-slide statistics; `convert_type`. | No arithmetic, rescale or "raster into chain" operation. |
| 0.5 import | `GeoJsonImporter` (QuPath-shaped, labels through the vocabulary, `measurements.<name>` properties, provenance); `LabelImageOperation` base (per-tile labels, anchor ownership). | Not in the bindings; not a stage; no label-mask path. |
| 0.6 measure | Producers measure their own objects at finishing; `AnnotationWriter` asserts measurements on existing objects; a layer can be bound as a raster with a provenance binding (`OperationContext::auxiliaryLayer`). | No operation that measures another stage's objects. |

## 5. Approaches considered

**Overall.** (A) Six library features plus their bindings, as here. (B) Put 0.1 and
0.2 in the server by parsing the Doxygen and the store with SQL. Rejected: the
server would re-implement parsing that drifts, and the viewer and Python users want
the same answers. (C) Do 0.1 to 0.3 only and let imports and measurement wait for
the inference tool. Rejected: without 0.5 and 0.6 the server cannot use external
objects at all, and the GeoJSON half is a bindings exposure away.

**0.1, where the parameter declarations come from.** (i) Each factory declares them
explicitly, next to its parser. (ii) A recording `OperationParameters` logs every key
the parser reads with the default it fell back to, and the catalog derives the
schema by parsing an empty bag. (iii) Both: explicit declarations as the source of
truth, the recorder as a test oracle. Chosen: (iii). The recorder alone cannot see
ranges, units or descriptions, and the parser's `throwBadValue` branches are not
enumerable; explicit declarations alone drift. The oracle makes drift a failing test.

**0.5, how a label mask becomes objects.** (i) A `LabelImageOperation` subclass whose
`predictLabels` copies the mask tile. Rejected: the base never joins across tiles and
drops regions larger than the halo, which is right for a network's tile output and
wrong for a whole-slide mask of regions. (ii) Trace the whole mask at one low level
in one pass. Rejected: not exact at the mask's own resolution and unbounded memory.
(iii) Run the existing tiled pipeline over the mask: `pixel.from_auxiliary` brings the
mask into the chain and `segment.contours` traces regions of equal value with its seam
joining. Chosen: (iii), exact under tiling by construction, with one verification on
`segment.contours` (§6.5).

**0.6, how another layer's objects get measured.** (i) An object stage reading pixels
per object from the scene. Rejected: random access to ten million regions, and the
object-stage framework is phase 1. (ii) A tile operation over a per-object identity
raster of the layer, anchor-owned, with a declared maximum object size, like
`segment.expand_cells` and `LabelImageOperation`. Chosen: (ii); bounded memory, exact,
and the same shape as the rest of the catalog. Objects beyond the size are skipped and
counted, never measured partially.

## 6. Design

### 6.1 Operation descriptions: `pipeline/parameter_descriptor.hpp`, `operation_catalog.hpp`

A `ParameterDescriptor` value class, binding-friendly:

```cpp
enum class ParameterType : int32_t {
    Int, Double, Bool, String, Enum, DoubleArray,
    MeasurementSelection,   // a comma-separated MeasurementKind list
    LayerBinding,           // names a layer bound to the stage (targetLayer)
    RasterBinding           // names an auxiliary raster binding (auxiliaryName, nuclei, limit)
};
class ParameterDescriptor {
    const char* name() const noexcept;
    ParameterType type() const noexcept;
    const char* description() const noexcept;     // one sentence, UTF-8
    const char* unit() const noexcept;            // "" when none; "px", "um", "sigma"...
    bool isRequired() const noexcept;             // no default: the parser throws without it
    bool hasDefault() const noexcept;             // the parser's fallback
    // default as text in the OperationParameters JSON form ("1.5", "true", "\"Otsu\"", "[1,2]")
    const char* defaultJson() const noexcept;
    bool hasMinimum() const noexcept;  double minimum() const noexcept;  bool minimumExclusive() const noexcept;
    bool hasMaximum() const noexcept;  double maximum() const noexcept;  bool maximumExclusive() const noexcept;
    int32_t enumCount() const noexcept; const char* enumAt(int32_t) const;  // Enum only
    int32_t toJson(char* buffer, int32_t capacity) const;   // the JSON Schema property
};
```

Built with a chaining builder (`ParameterDescriptor::integer("sigma").description(...)
.unit("px").minimum(0).defaultValue(1.5)`); the builder validates (a default inside the
range, enum defaults among the spellings) and throws `InvalidArgumentError` otherwise.

`OperationFactory` gains two virtuals with a default of "none declared" and one
non-virtual:

```cpp
virtual const char* description() const;            // one sentence; "" by default
virtual int32_t parameterCount() const;              // 0 by default
virtual const ParameterDescriptor& parameterAt(int32_t index) const;
```

Every built-in factory overrides them (34 operations today; the builder adds the
declarations beside each parser in `src/algorithm/**`). The framework-level keys
`targetLayer` (producers), `version` and `measurements` are declared by shared helpers
so their text is one place. The Python stand-in factory derives its descriptors from
the class's declaration snapshot (`python_operation.cpp`), with `Operation` gaining
optional `description`, `unit`, `minimum`, `maximum` and `choices` on its parameter
declarations in the bindings.

`OperationCatalog` gains:

```cpp
int32_t describe(const char* name, char* buffer, int32_t capacity) const;  // one operation
int32_t describeAll(char* buffer, int32_t capacity) const;                 // JSON array, nameAt order
```

The description of one operation is one JSON object:

```json
{"name":"pixel.gaussian_blur","description":"...","arity":"PerChannel",
 "supportedTypes":["Byte","Int16","Float32"],"requiresUniformTypes":false,
 "halo":{"x":4,"y":4},"producesObjects":false,"isDeterministic":true,"origin":"",
 "correctnessReference":"...","complexityNote":"...",
 "outputPlaneCount":"perInputPlane"|<int>,
 "parameters":{"$schema":"https://json-schema.org/draft/2020-12/schema","type":"object",
   "properties":{"sigma":{"type":"number","minimum":0,"default":1.5,"unit":"px","description":"..."},
                 "markers":{"type":"string","enum":["LocalMaxima","Auxiliary"],"default":"LocalMaxima"}},
   "required":["nuclei"],"additionalProperties":false}}
```

`unit` and the binding types are JSON Schema extension keywords (`"x-kind":
"layerBinding"`); the builder picks the spelling and uses it consistently. Figures
that depend on an instance (halo, working set) are the default-parameter figures the
factory already reports, and the description says so in a `"figuresFor":"defaults"`
member.

**Oracle test.** Under `SLIDEIO_PROCESSOR_TEST_SEAMS`, `detail::Bag` (the parser's
wrapper over `OperationParameters`) can record every key it reads with the fallback it
used. One registry test builds each built-in operation from an empty bag (or the
minimum required keys, from the declarations) with recording on, and asserts: the
set of keys read equals the set declared; each recorded fallback equals
`defaultJson()`; each required key is one the parser throws on when absent. An
operation whose parser reads a key conditionally (a key only read under one enum
value) is exercised once per enum value. Every operation registered at load has a
non-empty description.

### 6.2 Workspace summary: `run/workspace_summary.hpp`

```cpp
/// Writes the workspace as one JSON object. Reads with the store's visibility; works on
/// a read-only workspace while another process writes (UR-OBS-1).
int32_t describeWorkspace(Workspace& workspace, char* buffer, int32_t capacity);
```

The object, `summaryVersion` 1:

- `slide`: `path`, `sceneIndex`, `width`, `height`, `channels`, `pixelSize` {`um`,
  `overridden`}.
- `provenance`: the stored record (slide id, library version, created).
- `layers[]`: `name`, `kind`, `parent`, `objectCount`, `droppedObjectCount`,
  `writerStages[]`, `analysisLevel` when recorded, `measurementNames[]`: the names
  the layer's writer stages declare through their `measurements` selections and the
  names its annotating stages have asserted (`AnnotationStore`'s asserted columns),
  that is "may be present" from declarations, never a scan of the measurement rows.
- `rasters[]`: `name`, `type`, `planes`, `compression`, `isPopulated`, `writerStage`.
- `stages[]`: `name`, `status` (`Pending|Running|Complete|Failed|Cancelled`), `isStale`,
  `staleCause` when stale, `dependencies[]`, `isRunnable`, `runBlocker` when not,
  `outcome` (6.3), `record` (the stored stage record, embedded as JSON, which carries
  the pipeline and its parameters), `counters` when the stage has run: the stored
  counters of 6.3 (objects emitted, truncated, refined, annotated, skipped, imported,
  as `SlideRunResult` reports them), so a read-only observer sees them too.
- `vocabulary[]`: `name`, `origin`.
- `measurementNames[]`: the store-wide list.

Counts come from a new visibility-aware count on `ObjectStore` (completed stages
only, as queries default to); the existing `objectCountInLayer`, which counts every
row, keeps its meaning. The bindings expose it as
`Workspace.describe() -> dict`.

### 6.3 Cancellation outcome: `storage/types.hpp`, stage state, `StageRunner`, `SlideRun`

- `StageStatus` gains `Cancelled`. The store's stage table gains an `outcome` text
  column (empty for Pending, Running and Complete) and a `counters` column holding
  the run's counters as one JSON object (empty until the stage has run; the keys are
  the `SlideRunResult` counter names plus the import counters of 6.5). Store format
  v3; the v2 migration adds both columns empty and nothing else. A v3 store opened by
  a v2 reader is refused as a newer format, as today. The runner writes the counters
  with the final status, Complete, Failed or Cancelled alike.
- `StageStateWriter::setStatus(StageId, StageStatus, const char* outcome)`;
  `StageStateReader::outcome(StageId)`.
- `StageRunner::run()`: on `CancelledError`, the stage is set `Cancelled` with outcome
  `"cancelled"` and the error propagates; on any other error, `Failed` with the
  error's message as outcome (`ErrorContext::cause` text when wrapped), best effort as
  now. Writers are discarded as on failure.
- `Cancelled` behaves as `Failed` everywhere a status is consulted: it is not
  `Complete`, it blocks dependents, it is re-runnable, and a re-run discards nothing
  extra.
- `SlideRun`: a cancelled run leaves the running stage `Cancelled` and later stages
  `Pending`; `SlideRunResult` reports which stage was cancelled.
- Bindings: `StageStatus.CANCELLED`; `Workspace.stage_outcome(name)`; `run_stage`
  must release the GIL for its duration (verify; it is the condition for `cancel()`
  from another thread to work).

### 6.4 Pixel arithmetic: `algorithm/pixel/from_auxiliary.cpp`, `math.cpp`, `rescale.cpp`

Three per-pixel operations, halo zero, exact under tiling by construction.

**`pixel.from_auxiliary`** replaces the chain's planes with an auxiliary raster's.
Parameters: `auxiliaryName` (RasterBinding, required), `plane` (Int, -1 for all,
default -1), `planeCount` (Int, required when `plane` is -1: the raster's plane
count) and `outputType` (Enum of the sample types, required: the raster's type). The
engine resolves an operation's output type and plane count before any raster is
bound, so the operation states them and the run's auxiliary check refuses a bound
raster whose type or plane count differs, naming the binding. Arity: whole-input.
The operation declares that it reads no scene input: a new `Operation` flag
(`readsSceneInput()`, true by default) that the tile evaluator honours by skipping
the scene read when the chain's first operation returns false, so a label-mask
import (6.5) does not decode a slide level it discards.

**`pixel.math`** combines every input plane with an operand. Parameters:

| Key | Type | Default | Meaning |
|---|---|---|---|
| `operation` | Enum | required | `Add, Subtract, Multiply, Divide, Minimum, Maximum, Invert, Log, Exp, Abs, Clip, Scale` |
| `operand` | Enum | `Constant` | `Constant, Plane, Auxiliary`; ignored by the unary operations |
| `constant` | Double | 0 | the constant; for `Clip` the lower bound, for `Scale` the multiplier |
| `constant2` | Double | 0 | for `Clip` the upper bound, for `Scale` the offset |
| `plane` | Int | 0 | the operand plane of the input when `operand` is `Plane` |
| `auxiliaryName` | RasterBinding | "" | when `operand` is `Auxiliary` |
| `auxiliaryPlane` | Int | 0 | the operand plane of the auxiliary raster |
| `outputType` | Enum | `Same` | `Same, Float32, Float64` |

Semantics, fixed here: arithmetic in double; an integral output rounds half away
from zero and saturates; `Divide` by zero yields 0; `Invert` is `typeMax - x` for
integral types and `1 - x` for floating types; `Log` is the natural log of `max(x,
smallest positive normal)`; `Exp` and `Log` with `outputType Same` on an integral
input are refused at validation with a message naming the operation. A `Plane`
operand that is the plane itself is allowed. Unary operations yield one plane per
input plane; binary ones too, the operand broadcast to every plane.

**`pixel.rescale`** maps a whole-slide input range to an output range. Parameters:
`mode` (Enum `MinMax, Percentile, Fixed`, default `MinMax`), `lowPercentile` and
`highPercentile` (Double, 1 and 99), `inputLow` and `inputHigh` (Double, for `Fixed`),
`outputLow` and `outputHigh` (Double, 0 and 1), `outputType` (Enum as above, default
`Float32`), `clip` (Bool, true). `MinMax` computes the exact per-plane minimum and
maximum over the whole slide with a new min/max `Reduction` (one pass, any sample
type). `Percentile` uses the whole-slide histogram pass `pixel.threshold_percentile`
uses (`Histogram64` as a `Reduction`), with the same rule for input types: one bin
per value for 8- and 16-bit integers, and `histogramMinimum`, `histogramMaximum` and
`binCount` required for other types; a percentile is the bin's lower edge, and the
§8 reference is defined on that bin shape. `Fixed` needs no pass. A degenerate range
(low equals high) maps every pixel to `outputLow`.

Each declares its working set per level pixel as the others do, and its
correctness reference is the single-tile double-precision evaluation.

### 6.5 Imports as stages: `workspace/stage_definition.hpp`, `StageRunner`, `segment.contours`

A stage gains a third form, the import stage:

```cpp
enum class ImportKind : int32_t { GeoJson, LabelMask };
StageDefinition& importsFile(ImportKind kind, const char* path);   // exclusive with pipeline()
StageDefinition& importPolicy(ImportPolicy policy);                 // GeoJson: Strict by default
StageDefinition& labelValue(int64_t value, const char* label);     // LabelMask: value -> vocabulary label, repeatable
bool hasImport() const noexcept;  ImportKind importKind() const;  const char* importPath() const;
```

An import stage declares one written layer with `writesLayer` and no pipeline; the
stage record gains `"import":{"kind":"GeoJson"|"LabelMask","path":"...","policy":...,
"labelValues":{...}}` and `"pipeline":null`. The stage record version bumps to 2 once;
the object-stage fields of the cell-detection design join the same version when they
land (no release separates them), and the v1 reader fills both empty. The path enters
the canonical text, so a changed path is a changed stage and goes stale.

`StageRunner::run()` dispatches on `hasImport()`, after the same gate as a tile
stage (read-only, another runner, dependencies). Re-run preparation discards the
stage's prior objects as today. Then:

- **GeoJson**: `GeoJsonImporter(store, layer, stage).import(path, progress, token)`,
  with the file's provenance recorded on the stage; counts land on the runner as
  `objectsImported`, `labelsRegistered`, `featuresSkipped`.
- **LabelMask**: the runner opens the file through SlideIO (`slideio::openSlide`, scene
  0), requires one plane of an integral type, and requires its size to equal the
  slide's level-0 size or one pyramid level's size, which becomes the stage's analysis
  level; otherwise `StageError` naming the stage, the file's size and the levels. It
  binds the mask as an auxiliary raster named `mask` over a scene-backed
  `TileRasterSource` (new, `masks/scene_raster_source.hpp`, the inverse of
  `label_scene.hpp`) and builds the pipeline `[pixel.from_auxiliary(auxiliaryName:
  "mask"), segment.contours(valueMode: Distinct, ...)]` targeting the written layer,
  then executes it as a tile stage. Each object carries measurement `maskValue` (the
  pixel value, unit none) and, when `labelValue` maps that value, the label; values
  not mapped leave the object unlabelled. Zero is background.

`segment.contours` gains `valueMode` (Enum `Distinct, Foreground`, default
`Distinct`, the current behaviour: each maximal connected set of one non-zero value
is one region, two touching regions of different values are two objects sharing an
edge, and the seam join key carries the value so fragments of one region join across
tiles and fragments of different values never do, as `contours.cpp` does today).
`Foreground` is new: every non-zero pixel is one foreground, so touching regions of
different values are one object. A stored stage record without the key replays as
`Distinct`, unchanged. The label-mask import sets `Distinct` explicitly.

Import stages enter the pipeline file: `pipeline_file.cpp` accepts stage record
version 2, the file's `formatVersion` stays 1 (the record version is the stage's
own), and the path in the file is the default. `SlideRun::importPath(const char*
stage, const char* path)` overrides it for every run of
that `SlideRun` object (the override is stored and never cleared), so a file reused
across slides names each slide's mask or GeoJSON at run time; an override for a stage
that is not an import stage, or a missing file at run time, is a `StageError` naming
the stage. The
level-matching rule for a mask is exact size only; the message names the nearest
level.

The bindings expose `StageDefinition.imports_file(kind, path)`, `import_policy`,
`label_value`, `SlideRun.import_path`, and the three counters on the stage result. `importRoiPolygon` is
exposed too (`Workspace.roi_from_geojson(path)`), since an agent restricting a run
to an annotation needs it.

### 6.6 Measuring another layer's objects: `algorithm/measure/measure_intensity.cpp`

**`measure.intensity`**, an operation that reads the chain's planes (whatever earlier
operations made of the pixels, stain deconvolution included) under each object of a
bound layer and asserts intensity measurements on that object.

Parameters: `objects` (LayerBinding, required: the layer bound through
`StageDefinition::readsLayerAsRaster` with the identity policy below), `measurements`
(MeasurementSelection, default `IntensityMean,IntensityStdDev,IntensityMin,IntensityMax`;
`PlaneMean` allowed; geometric kinds refused at validation), `maximumObjectSizePx`
(Int, default 256: the halo, as `LabelImageOperation` and `expand_cells` declare it),
`prefix` (String, default "": a measurement-name prefix so one layer can be measured
over two chains, e.g. `dab.intensity.mean`).

The layer-as-raster binding gains an identity policy: `readsLayerAsRaster(layer,
name, RasterPolicy::ObjectIdentity)` delivers a per-tile `Int32` plane where every
stored object intersecting the halo rect has one value distinct within the tile,
rasterised object by object in ascending `ObjectId` order (a later object overwrites
an earlier at any overlap, deterministically), with the tile-local value table
mapping each value to its `ObjectId` and bounding box reachable through
`OperationContext::auxiliaryObjectAt(name, value)`. The label policy that exists
stays the default. The builder extends `makeLabelMaskSource` or adds a sibling.

One tile: for each value in the plane, the object's bounding box is known from the
table. The tile owns the object when the box's anchor (its top-left corner) lies in
the half-open tile rect. An owned object whose box fits inside the halo rect is
measured over every plane: count, sum, sum of squares, minimum, maximum, over the
pixels carrying its value; NaN samples are skipped and a compartment with no sample
yields no measurement, as the cell-detection design says for compartment means. The
results go to the stage's `AnnotationSink` through the provenance binding
(`provenanceAuxiliaryName` as `expand_cells` does for edges). An owned object whose
box exceeds the halo rect is skipped and counted (`countTruncatedObjects`, surfaced
on the run as the truncated count is today); it is never measured partially. The
operation needs no finishing across tiles.

Measurement names: `intensity.mean`, `intensity.stddev`, `intensity.min`,
`intensity.max` with the plane index suffix the existing kinds use for multi-plane
input, and `plane<i>.mean` for `PlaneMean`, all under `prefix` when set.

The stage declares `readsLayerAsRaster(L, "objects", ObjectIdentity)` and
`annotatesLayer(L)`; it depends on L's producer through the existing graph. Measuring
imported objects (6.5) in a deconvolved plane is then one stage of two operations.

## 7. Bindings (separate repository, same plan)

The bindings are the sibling checkout `D:/Projects/slideio/slideio-processor-python`
(`src/python_operation.cpp` holds the stand-in factory and its declaration snapshot,
kinds and defaults only today).

- `catalog()` returning the parsed `describeAll()` as a list of dicts; `describe(name)`.
- `Operation` subclass declarations gain `description`, `unit`, `minimum`, `maximum`,
  `choices`; the stand-in factory maps them to descriptors.
- `Workspace.describe()`, `stage_outcome()`, `StageStatus.CANCELLED`, GIL release in
  `run_stage` verified.
- `StageDefinition.imports_file`, `import_policy`, `label_value`;
  `Workspace.roi_from_geojson`; import counters on results.
- The new operations need nothing: they are catalog entries.

## 8. Verification

- **0.1**: the oracle test of 6.1 over every built-in; `describeAll()` parses as JSON
  and every `parameters` member validates as a JSON Schema (a small checker in the
  tests, not a dependency); a Python operation with declarations describes itself the
  same way; a factory with no declarations fails the registry test.
- **0.2**: a workspace with two layers, one raster, three stages in each status, an
  imported label and a stale stage describes every field; a read-only workspace opened
  while a writer runs describes without error and shows only completed stages' counts.
- **0.3**: cancel mid-stage leaves `Cancelled` with outcome `cancelled`; an operation
  that throws leaves `Failed` with its message; a dependent of a cancelled stage is
  blocked and names it; a v2 store migrates to v3 and reads its stages unchanged.
- **0.4**: each operation against a single-tile double-precision reference, on every
  supported type, tiled and untiled equal to the last bit for integral output and
  within one ulp for float output; `Divide` by zero, saturation, `Invert` on each type
  family, `Log` on zero; `pixel.rescale` on a slide whose planes have different
  ranges; `from_auxiliary` over a stored raster and over a rasterised layer.
- **0.5**: a QuPath GeoJSON import as a stage, re-run replaces, stale on path change,
  cancel mid-import leaves nothing and `Cancelled`; a label mask with regions spanning
  tiles traced identically at two tile sizes and equal to the mask's connected
  components; a mask whose size matches no level is refused naming the levels;
  `labelValue` mapping and `maskValue` measurement; `Distinct` versus `Foreground` on
  two touching values.
- **0.6**: imported nuclei measured in a deconvolved plane equal a per-object
  double-precision reference; invariance at two tile sizes; an object larger than the
  halo is skipped and counted, not measured; `prefix` yields distinct names for two
  stages over one layer; the identity raster keeps two touching objects of one label
  distinct.
- The no-test-seams build and `check-no-test-seams.sh` stay clean; the recorder is a
  seam.

## 9. Documentation and traceability

Requirements: new entries under §6 (operation descriptions), §9 (workspace
description, import stages), §11 (cancel outcome), §7 (the three pixel operations),
§8 (`measure.intensity`, `valueMode`); the plan assigns ids and traceability rows.
`docs/requirements.md` §15 keeps ML inference out and gains a line that label-mask
import is how external inference enters. The README's catalog sentence lists the new
operations. `docs/roadmap-mcp.md` marks phase 0 items as designed here.

## 10. Order of work

1. 0.3 cancellation outcome (small, touches the store format first so later tests
   build on v3).
2. 0.1 descriptors, catalog JSON, oracle test, then the 34 declarations.
3. 0.2 workspace summary.
4. 0.4 the three pixel operations.
5. 0.5 import stages: GeoJSON first, then `valueMode`, the scene raster source, label
   mask.
6. 0.6 identity policy, then `measure.intensity`.
7. Bindings for each, in the same order, in the bindings repository.

## 11. Left to the builder

- The JSON Schema extension-keyword spellings and the exact shape of `defaultJson`.
- How the recording seam attaches to `detail::Bag` without touching release builds.
- Whether `makeLabelMaskSource` is extended or a sibling source is added for the
  identity policy, and how the per-tile value table reaches `OperationContext`.
- The migration mechanics for v3 and the names of the outcome and counters columns.

## 12. Calls made after the builder check

A builder's read (2026-12-26) raised eight questions. Settled here, as the author's
calls:

- Stage counters are not persisted today; they ride the v3 bump as one JSON column, so
  an observer sees them (6.2, 6.3). The layer count in the summary is a new
  visibility-aware count; `objectCountInLayer` is unchanged.
- Per-layer measurement names come from declarations and asserted columns, not a scan
  of the measurement rows (6.2).
- `pixel.rescale`: exact min/max by a new reduction; percentiles by the existing
  histogram pass with its input-type rule, bin-quantised (6.4).
- `pixel.from_auxiliary` states its output type and plane count as parameters, checked
  against the bound raster; and declares that it reads no scene input, a small engine
  flag, so a label-mask import does not decode the slide (6.4, 6.5).
- `segment.contours`' current behaviour is `Distinct`; it stays the default (6.5).
- The bindings checkout is named in §7.
- `targetLayer` is optional with default `""`; a parameter whose fallback depends on another parameter is declared without a default (6.1).
- `measure.intensity` as delivered (6.6): it reads the layer through the existing
  `ObjectAnchor` raster, where overlapping pixels go to the object with the smallest
  id. The halo is `maximumObjectSizePx` + 1 pixels, since an anchor may lie one pixel
  beyond its object. An oversize object is skipped and counted only when its visible
  pixels reach the halo's side. One with parts farther apart, or hidden there under
  a smaller id, is measured over its visible pixels, because the operation cannot see
  the object's bounding box. SDS 06 §6.8 and UR-SEG-14 state the limit.
- An imported GeoJSON file's own provenance is not stored, only the path and the
  counts (6.5); a follow-up.

Two questions were the user's, decided with the approval (2026-12-26): import
stages may appear in a pipeline file and in `SlideRun`, with a per-run path override
per stage; and the label-mask level-matching rule is exact size only, resampling being
a separate feature. Both are in §1 and §6.5.
