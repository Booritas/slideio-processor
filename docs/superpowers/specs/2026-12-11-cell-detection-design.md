# Cell detection: `segment.expand_cells` and object stages with `object.threshold_classes`

Status: draft for approval, 2026-12-11. Builds on the object-refinement design
(`2026-12-10-object-refinement-design.md`), the nucleus example in the bindings
(`examples/nucleus_segmentation.py`) and the storage, workspace and pipeline SDS
chapters it cites.

## 1. Intent

A caller runs an H&E or IHC slide through the processor and gets cells, not only
nuclei: for every nucleus the library already finds, the cell around it, with the
nucleus, the cytoplasm ring and the whole cell measured separately. On an IHC slide
every cell is then scored positive or negative (or into 0, 1+, 2+, 3+) for the
slide's one marker, so a report can give positive and negative counts and the
positive fraction per region.

The user decided (2026-12-11):

- H&E and IHC slides; one marker per slide for now.
- A cell is its nucleus grown outward by a radius, stopped where it meets a
  neighbour's growth and where tissue ends. Neither H&E nor the IHC counterstain
  marks membranes, so no edge is looked for.
- Positive is decided by caller-supplied cut-offs on one compartment's mean marker
  density (option 1 of the four discussed: fixed cut-offs, slide-adaptive,
  reference-population, trained classifier). The mechanism must take other decision
  rules later without re-detecting cells.
- Approach A below: a cell operation plus an object-level scoring stage.

## 2. Goals, non-goals, anti-goals

Goals.

- G1 A catalog operation `segment.expand_cells` that reads a nucleus layer and emits
  one cell per nucleus, exact at any tile size, with a parent edge from the nucleus
  to its cell and compartment measurements on the cell.
- G2 A new kind of stage, an object stage, that runs a rule over stored objects
  selected by a query, not over tiles, and attaches a label and a measurement to
  each. The first rule is `object.threshold_classes`.
- G3 Re-scoring with new cut-offs re-runs only the scoring stage; cells stay.
- G4 The rule interface has the seam the later decision rules need: a pass over the
  whole selection before any object is scored.
- G5 Bindings expose both, and a worked IHC example runs tissue, nuclei, cells and
  scoring end to end and prints counts per class.

Non-goals.

- N1 Membrane or cytoplasm boundary detection from a stain. Growth is radial.
- N2 Two markers on one slide, multiplex fluorescence, and per-marker scoring of
  more than one marker. Stain separation of a double stain is a later design.
- N3 Slide-adaptive, reference-population and learned rules. G4 leaves them room;
  this design builds none of them.
- N4 Cytoplasm rings as stored objects. The ring is measured, not stored (approach C
  was not chosen).
- N5 The merge action of `segment.refine_objects`, still a follow-up there.
- N6 H-score or Allred aggregation as a built-in report. The example computes an
  H-score from the class counts in a few lines of Python; a report kind is later.

Anti-goals (a failure even if it works).

- A1 A cell operation whose output changes with the tile size, or a scoring stage
  whose result depends on the order objects are visited.
- A2 Positive decided by anything the caller did not set. No hidden normalisation,
  no automatic threshold.
- A3 Scoring that silently assigns a class to a cell whose measurement is missing.
- A4 Growth that claims pixels outside the tissue mask when one is bound, or the
  pixels of a nucleus that gets no cell.

## 3. Approaches considered

A. **Cell operation plus an object-level scoring stage** (chosen). One producer
operation grows cells and measures compartments; a new stage kind scores stored
cells by query. Re-scoring never re-detects; later rules, which need the whole
selection, slot into the same stage. Cost: a new stage kind with its own record,
staleness and runner path.

B. **Scoring inside the cell operation.** Cut-offs as parameters of the cell
operation, the class set as the cell is emitted. Smallest build, nothing new in the
workspace. Rejected: a tile never sees the slide's distribution, so every later rule
would need A's stage anyway, and a changed cut-off re-grows every cell.

C. **Compartments as their own layers.** Cells and cytoplasm rings as objects in
two layers, measured by the existing path, linked by parent edges. Rejected: three
times the objects, and ratios and scoring would join across objects through edges
for no benefit the user asked for.

## 4. Framework extensions

### 4.1 Object stages: `workspace/stage_definition.hpp`, `workspace/stage_runner.hpp`

A stage today is a `PipelineSpec` run over the tile grid. An object stage is the
second form: a selection and a rule, run over the stored objects the selection
yields.

```cpp
class StageDefinition {
    // ...existing...
    /// Makes this an object stage: the rule runs over the objects `selection`
    /// yields, which must name one layer. Implies annotatesLayer(that layer).
    /// Exclusive with pipeline(): declaring both is refused at declare().
    StageDefinition& selectsObjects(const ObjectQuery& selection);
    /// The rule, by catalog name (an `object.*` operation) with its parameters.
    /// One rule per stage.
    StageDefinition& objectRule(const char* name, const OperationParameters& parameters);
    bool hasObjectRule() const noexcept;
    const ObjectQuery& selection() const;           // throws when !hasObjectRule()
    const char* objectRuleName() const;              // likewise
    const OperationParameters& objectRuleParameters() const;
};
```

The stage record (SDS 04 4.3, `stage_record.cpp`) gains `selectsObjects` (the
query's canonical text, as `readsLayerAsRaster` with a query already spells it) and
`objectRule` (`{"name": ..., "parameters": ...}`); `pipeline` is `null` for an
object stage. Both enter the canonical text, so a redeclaration with different
cut-offs is a changed stage and goes stale, and a redeclaration with the same ones is
equal. The stage record version is bumped; the v1 reader fills the new fields empty.

`StageRunner::run()` dispatches on `hasObjectRule()`. The object path, at the gate:
the selection's layer must exist and be annotatable (declared through
`annotatesLayer`, which `selectsObjects` implied); the rule must be in the catalog
and accept its parameters; `validate()` of the rule runs. Then, as for a tile stage,
it prepares a re-run (`discardAnnotationsOfStage` already does what is needed), and
executes:

1. `rule.prepare(selection)`: one pass over the selection with a read-only cursor.
   The threshold rule's `prepare` is empty. This is G4, the seam for later rules.
2. One pass over the selection with a cursor; for each object,
   `rule.apply(ObjectView, AnnotationSink&)`. The view gives the record, its stored
   measurements (producer and asserted) and the vocabulary. Writes go through the
   stage's `AnnotationWriter`, batched as it already batches.
3. Counters: `objectsAnnotated()`, `objectsSkipped()` on `StageRunner`, surfaced on
   `SlideRunResult` as the refinement counters are (`stageObjectsAnnotated`,
   `stageObjectsSkipped`).

Object stages run single-threaded over the cursor. The selections in question are
hundreds of thousands of cells with a handful of comparisons each; parallelism is a
follow-up if a profile asks for it.

Staleness (4.5): an object stage reads its selection's layer and annotates it, so it
is downstream of that layer's producer and of any stage the selection names by
stage; it is upstream of nothing a layer-based graph sees, except through
`dependsOn`. Reports that read labels asserted by it read the store, not a layer, as
they do today.

### 4.2 Object rules: `pipeline/object_rule.hpp`

```cpp
class ObjectView {
public:
    const ObjectRecord& record() const noexcept;
    ObjectId id() const noexcept;
    /// A measurement by name: the producer's, else the one asserted by any stage;
    /// false when absent.
    bool measurement(const char* name, double& out) const;
    const VocabularyRegistry& vocabulary() const noexcept;
};

class ObjectRule {
public:
    virtual ~ObjectRule();
    virtual const char* name() const noexcept = 0;
    virtual void validate() const = 0;                 // parameters, at the gate
    /// Sees the whole selection before apply(); may compute what apply() needs.
    virtual void prepare(ObjectSelection& selection) = 0;
    /// True when the object was annotated; false when skipped.
    virtual bool apply(const ObjectView& object, AnnotationSink& sink) = 0;
};
```

`ObjectSelection` wraps a cursor factory: `prepare` may iterate the selection any
number of times. Rules register in the catalog under `object.*` beside the
`Operation` factories; the catalog tells the two apart, and a `PipelineSpec` naming
an `object.*` operation, or an `objectRule` naming a pixel one, is refused at the
gate by name.

### 4.3 A producer declares the edge its tags assert: `pipeline/operation.hpp`

The refinement design (5.2) lets an operation emit an object with a provenance tag
that the framework turns into a derived-from edge once the object has its id. A
cell is not derived from its nucleus; the nucleus is inside it. The operation
therefore declares the kind of edge its tags assert, once, for its life:

```cpp
enum class EmitEdge : int32_t { DerivedFrom, Contains, NoEdge };
virtual EmitEdge Operation::provenanceEdge() const;   // DerivedFrom
```

`emitObject(record, tag)` keeps its two arguments; the kind is the operation's
`provenanceEdge()`, read for the layer the operation produces. With `Contains`, the
tag is the anchor of an existing object of the layer bound through the operation's
`provenanceBinding()`, and the framework asserts
`assertParent(child = tagged, parent = emitted)` where it asserts derived-from today.
`EdgeStore::assertParent` requires both layers semantic and the parent's layer a
proper ancestor of the child's (SDS 03 3.6), so the gate of the stage runner
(SDS 04 4.4) refuses a `Contains` producer at validation when the target layer is not
a proper ancestor of the tagged layer, naming both. `EdgeStore` already refuses a
child with two parents, which is the right failure if two cells claim one nucleus.
`NoEdge` carries the tag without asserting anything; it exists for the admission
rule below.

**Admission at the tag.** The tile filter admits an emitted object by its geometry
anchor, the polygon's top-left vertex (`TileObjectFilter::admits`). A cell's top
vertex lies up to `radius` above its nucleus, so a cell whose top crosses a seam
would be admitted by no tile under that rule. The plan therefore decides per
producer (`RunPlan::admitAtTag`, one flag per operation): true for an
object-producing operation that names a provenance binding and whose
`provenanceEdge()` is not `DerivedFrom`. The decision is that producer's own, and
then the filter and the mask judge the tag's anchor, the nucleus's, for each of its
tagged objects, not the record's own anchor, whether the object is emitted whole or
through the seam merger: a cell is owned by the tile that owns its nucleus, and a
cell is admitted by a mask or ROI exactly when its nucleus is. Every other producer
of the run, a derived-from one included, keeps the rule it has today, so
`segment.refine_objects` is unchanged. This agrees with SDS 05 5.5.

### 4.4 Labelled exact distance: `algorithm/detail/labelled_distance.hpp`

`exactDistance` (refinement design 7.1) gives the exact Euclidean distance to the
nearest seed pixel. Cell growth needs which seed. The detail function
`labelledDistance(operationName, seeds, maximum, origin, size, outDistance, outLabel)`
runs the same two-pass envelope algorithm carrying, per output pixel, the seed pixel
that realised the minimum, and reads its label from the seed raster. Ties between
seeds at equal distance go to the seed pixel with the smaller column, then the smaller
row, which is what the envelope walk gives and what makes the assignment independent
of the order seeds are visited (A1). Working set is the
distance transform's plus one `int64` per pixel of the row envelope.

### 4.5 Compartment measurement names: `algorithm/measure/measure.hpp`

Three new measurement names per plane and compartment, the compartments being
`nucleus`, `cytoplasm` and `cell`:

| Name | Unit | Meaning |
|---|---|---|
| `nucleus.area`, `cytoplasm.area` | SquarePixels | level-0 pixels of the compartment; `area` stays the cell's |
| `nucleus.fraction` | Dimensionless | `nucleus.area / (nucleus.area + cytoplasm.area)`, a ratio of pixel counts: at a non-integer level scale the polygon's `area` drifts from the compartments' pixel sum by O(perimeter) and `nucleus.area / area` could exceed 1 |
| `nucleus.plane.<i>.mean`, `cytoplasm.plane.<i>.mean`, `cell.plane.<i>.mean` | Intensity | mean of input plane `i` over the compartment |

A compartment's plane mean (`nucleus`, `cytoplasm` or `cell`) is absent, not zero, when
the compartment has no sample of that plane that is not NaN; infinities count as
samples (A3). `<i>` is
the plane index in the chain's input to the operation, so a caller who orders the
deconvolution's planes knows which is the marker. No `MeasurementKind` is added: the
cell operation always writes these; `measure.*` kinds stay as they are.

## 5. The operation: `segment.expand_cells`

A producer, last in its chain, like `segment.refine_objects`. Its chain's pixel
planes are what it measures; the nuclei come through a layer-as-raster binding.

### 5.1 Parameters

| Key | Type | Default | Meaning |
|---|---|---|---|
| `nuclei` | string | required | binding name of the nucleus layer read as `ObjectAnchor` |
| `radiusPx` | int | required, >= 1 | growth distance from the nucleus boundary, pixels at the analysis level |
| `maximumNucleusSizePx` | int | required, >= 1 | the longest nucleus bounding-box side the operation grows, analysis-level pixels; longer nuclei get no cell and are counted oversize |
| `limit` | string | `""` | optional binding name of a raster; growth never enters a pixel whose first plane is 0 |
| `containsEdges` | bool | `true` | assert a parent edge from each nucleus to its cell (`EmitEdge::Contains`); false emits with `NoEdge` |
| `targetLayer` | string | absent: valid only when exactly one layer is bound | the cell layer |

The level: the stage's analysis level, as for every producer. Both sizes are in
pixels at that level, like every other operation's (`maximumDistancePx`,
`maximumObjectSizePx`); a caller converts from micrometres with the scene's pixel
size and the level scale, as the bindings' examples do, so the `Operation` contract
and the run plan, which sum halos before the run is resolved, stay as they are.
Halo: `2 * maximumNucleusSizePx + 2 * radiusPx`, declared through the existing halo
mechanism (twice the size, so an oversize competitor cut by the halo edge is judged
as at every other tile size, 5.3).

### 5.2 What one tile does

1. **Seeds.** Read the `nuclei` raster over the halo rect: each pixel holds the
   packed anchor of the nucleus covering it, or -1. Collect the set of anchors seen.
2. **Eligible nuclei.** For each anchor: the nucleus's bounding box within the halo
   rect. If a side exceeds `maximumNucleusSizePx`, the nucleus is oversize: it is not
   a seed, its pixels are blocked as if the limit raster were 0 there, so no
   neighbour's cytoplasm grows into a clump (A4), and the tile owning its anchor
   pixel counts it (`countOversizeObjects`). A nucleus whose box touches the halo
   edge is beyond reach of any cell this tile owns (5.3) and is kept as a seed only
   for the competition.
3. **Growth.** `labelledDistance` over the halo rect with the eligible nuclei as
   seeds and `maximum = radiusPx`. A pixel within the radius of some seed, and
   admitted by `limit` when bound, belongs to the nearest seed. The pixels of a
   nucleus belong to it whatever the limit says: the limit bounds growth, not the
   nucleus, so `nucleus.area` equals the nucleus's own `area` and no cell is empty.
4. **One piece per cell.** The pixels assigned to a nucleus may fall apart where the
   limit raster cuts them. The cell is the 4-connected component that holds the
   nucleus; the rest is dropped.
5. **Ownership.** A cell is emitted by the tile whose rect holds the nucleus's anchor
   pixel and whose mask admits it, the rule of the refinement design, which the
   admission-at-the-tag rule of 4.3 makes the framework's own.
6. **Emit.** The cell's polygon (rings traced as every producer traces them), with
   `emitObject(std::move(record), nucleusAnchor)` (the operation's `provenanceEdge()`
   being `Contains`, or `NoEdge` when `containsEdges` is false), and the measurements of 4.5 computed from the
   chain's planes over the three pixel sets.
7. **Counters.** Oversize as above; `countKeptWholeObjects` is not used; a nucleus
   with no cell for any other reason cannot happen, since the nucleus's own pixels
   are always its cell's.

### 5.3 Why it is exact at any tile size

A pixel's owner depends only on seeds with a pixel within `radius` of it. Every
pixel of a cell owned by this tile is within `radius` of its nucleus, whose box lies
within `maximumNucleusSize` of an anchor in the tile rect, so the pixel is within
`maximumNucleusSize + radius` of the rect, and any competing seed pixel within
`maximumNucleusSize + 2 * radius`. The halo is `2 * maximumNucleusSize + 2 * radius`,
so every competition a tile decides for a cell it owns sees the same seeds whatever
the tile size. A competing nucleus cut by the halo edge contributes only pixels beyond
the seed bound, which cannot win, but its bounding box is judged too: a competitor cut
by a halo of only `maximumNucleusSize + 2 * radius` could look eligible in one tiling
and oversize in another, whereas with twice the size in the halo a nucleus that can
influence a tile's pixels is seen whole in that tile's halo or already shows a side
over the cap, so it is judged the same at every tile size. The limit raster is read
over the same rect. Ties are broken by the seed pixel's position, the smaller column
then the smaller row (4.4).

### 5.4 Memory and validation

Declared working set: 509 B per halo pixel (`kBytesPerPixel`): the nuclei's hash
map (96), tracing and emission as `segment.watershed` declares them (288), per
region its chosen flag, tag and cell index (13) and the two compartments' sums per
cell (2 x 56); the growth's arrays are freed before tracing. The meter measures up
to 456.3 B per halo pixel in the worst case (every pixel its own nucleus). The
declaration bounds tile concurrency and the memory budget: at radius 10 and size 120
with 256-px tiles the halo'd side is 776 px, about 306 MB declared per tile, a figure
dominated by numerous tiny cells. A cell is at most `maximumNucleusSizePx + 2 *
radiusPx` across. `validate()` refuses a radius or size below 1, an empty `nuclei` name, and a
`limit` name equal to `nuclei`; the gate refuses `containsEdges` when the target
layer is not a proper ancestor of the nuclei layer (4.3). Binding faults (no raster under `nuclei`, a
content other than `ObjectAnchor`) surface on the run's first tile, as the
refinement design's binding checks do.

## 6. The rule: `object.threshold_classes`

| Key | Type | Default | Meaning |
|---|---|---|---|
| `measurement` | string | required | the measurement name read from each object |
| `cutoffs` | array of double | required, ascending, at least one | bin boundaries; value < cutoffs[0] is bin 0, cutoffs[k-1] <= value < cutoffs[k] is bin k, value >= last is the last bin |
| `classes` | array of string | required, `cutoffs.size() + 1` names | the workspace-local label asserted for each bin, added to the vocabulary at validate() when missing |
| `missing` | string | `"skip"` | `"skip"` leaves an object without the measurement unannotated and counts it; or a class name, which such an object gets |

For every object: read `measurement` through the view; find the bin; assert the
bin's label and the measurement `class` (Dimensionless, the bin index as a double).
`prepare` is empty. `validate()` refuses unsorted cut-offs, a `classes` count that
does not match, a duplicate class name, a `missing` naming no class, and a NaN
cut-off. Binary scoring is one cut-off and two classes; HER2-style 0 to 3+ is three
and four.

## 7. The stages, as a caller declares them

An IHC nuclear marker (Ki67) at level 0, after the example's tissue and nuclei
stages. The layers are declared pixel, then `tissue`, then `cells` beneath it, then
`nuclei` beneath `cells`: the parent edge needs the cell layer above the nucleus
layer (4.3). The nucleus example declares nuclei directly under the pixel layer, so
the IHC example is a new script with its own layer layout; a workspace built by the
nucleus example can still grow cells with `containsEdges` false. At 0.25 µm per
pixel, a 5 µm radius and a 20 µm nucleus are 20 and 80 pixels:

```cpp
PipelineSpec cells;
cells.operation("pixel.stain_deconvolution", OperationParameters().setString("stains", "H-DAB"));
cells.operation("segment.expand_cells", OperationParameters()
    .setString("nuclei", "nuclei")
    .setInt("radiusPx", 20)
    .setInt("maximumNucleusSizePx", 80)
    .setString("limit", "tissue")
    .setString("targetLayer", "cells"));
StageDefinition cellStage("cells");
cellStage.readsLayerAsRaster("nuclei", nucleiLayer, LayerRasterContent::ObjectAnchor)
         .readsLayerAsRaster("tissue", tissueLayer, LayerRasterContent::Membership)
         .writesLayer(cellsLayer)
         .pipeline(cells);

StageDefinition scoring("ki67");
scoring.selectsObjects(ObjectQuery().layer(cellsLayer))
       .objectRule("object.threshold_classes", OperationParameters()
            .setString("measurement", "nucleus.plane.1.mean")
            .setDoubleArray("cutoffs", {0.2})
            .setStringArray("classes", {"ki67-negative", "ki67-positive"}));
```

A membrane marker scores `cytoplasm.plane.1.mean` instead. Counts per class per
region come from the existing reports: an `ObjectQuery` by label within a polygon,
counted; the example prints negative, positive and the fraction for the ROI.
`OperationParameters` gains `setDoubleArray` and `setStringArray` if it lacks them;
the refinement design spelt its `actions` as a JSON string, which stays legal here
too.

## 8. Verification

Tests, by plan.

Cell operation (`tests/algorithm/test_expand_cells.cpp`, the support harness):

- Two discs 30 px apart, radius 10: two cells, each the disc grown by 10, touching
  nowhere; areas and `nucleus.fraction` exact against a brute-force nearest-seed
  reference.
- Two discs 12 px apart, radius 10: the boundary between the cells is the
  perpendicular bisector, pixel for pixel against the reference; a tie pixel goes to
  the seed pixel with the smaller column, then the smaller row.
- A limit raster with a gap: no cell pixel in the gap; a cell cut into two pieces
  keeps the piece with its nucleus.
- Oversize nucleus: no cell, oversize counter 1, other cells unaffected.
- Compartment means against sums computed by hand on a synthetic two-plane input;
  `cytoplasm.*` absent when the nucleus fills the cell (radius so small no pixel is
  added).
- Tiling invariance at three tile sizes, including a tile size smaller than a cell,
  with cells crossing seams; same objects, same measurements, same edges.
- Parent edges: every cell has its nucleus as a child; no nucleus has two parents.

Object stages (`tests/workspace/test_object_stage.cpp`, `tests/run/test_slide_run.cpp`):

- Declare, record round trip, equality with the same rule, inequality with a changed
  cut-off; a stage with both a pipeline and a rule is refused.
- Run over a layer of nine objects with a producer measurement: labels and `class`
  asserted as the cut-offs say; `missing` skip counts and leaves no label; `missing`
  class assigns.
- Re-run after redeclaration with new cut-offs: old annotations gone, new ones there,
  objects untouched.
- Staleness: the scoring stage goes stale when its layer's producer re-runs.
- Catalog: an `object.*` name in a `PipelineSpec` and a pixel name in `objectRule`
  are refused at the gate by name.
- `SlideRunResult` carries the new counters.

Bindings: wheel builds; the IHC example runs on the test slides; pytest covers the
new definition methods, the parameters and the counters.

## 9. Documentation and traceability

- SDS 03 (3.7 annotations unchanged in contract; note the new asserting stage kind),
  04 (4.2 definition, 4.3 record version, 4.4 runner object path, 4.5 staleness),
  05 (object rule interface, `EmitEdge`), 06 (`segment.expand_cells`,
  `object.threshold_classes`), 07 (labels in reports, unchanged), 08 (diagrams),
  09 (`SlideRunResult`).
- New requirements: UR-SEG-12 (cell expansion), UR-STG-11 (object stages),
  UR-CLS-1 (threshold scoring). `docs/traceability.md` rows added by hand (the
  generator follow-up stands).
- `docs/algorithms/` gains the cell expansion write-up beside the existing ones.
- Bindings `README` and the example manual, with the data-protection note the
  nucleus manual carries.

## 10. Follow-ups, named

- Slide-adaptive and reference-population rules as `object.*` rules using `prepare`.
- Two markers per slide: stain separation of a double stain and per-marker scoring.
- H-score and Allred as report kinds.
- The merge action of `segment.refine_objects`.
- Parallel object stages, if profiling asks.
- A learned classifier: a separate design with its validation obligations.

## 11. Calls made after the builder check

A reviewer read the draft as a builder; four places would have made them guess.
Each was settled as below, none changing what the user asked for.

1. **Who owns a cell.** The tile filter admits by the geometry anchor, which for a
   cell can lie a radius above its nucleus, so the draft's ownership rule could not
   run. Settled by admission at the tag (4.3): the tagged objects of a `Contains` or `NoEdge` producer are
   judged at the nucleus's anchor pixel. The alternative, owning by the cell's own
   anchor, would have widened the halo to size plus three radii and let a mask or
   ROI edge admit a cell while rejecting its nucleus.
2. **Micrometres.** Operations resolve their halos before the run knows the pixel
   size, and every catalog operation takes pixels. The parameters are `radiusPx`
   and `maximumNucleusSizePx` at the analysis level; the example converts.
3. **Layer hierarchy.** A parent edge needs the cell layer a proper ancestor of the
   nucleus layer. The gate refuses otherwise, a `containsEdges` switch (default
   true) lets a workspace with nuclei directly under the pixel layer grow cells
   without edges, and the IHC example declares tissue, cells, nuclei in that order
   as a new script; the nucleus example is unchanged.
4. **Pixels nobody should claim.** An oversize nucleus blocks growth as the limit
   raster does, so a clump never becomes its neighbours' cytoplasm. A nucleus's own
   pixels are its cell's whatever the limit says, so `nucleus.area` equals the
   nucleus's `area` and no cell is empty.

## 12. Left to the builder

- Exact names in the stage record JSON and the record version number; the
  `pipeline_file.cpp` version check moves with it; `sameDeclaration` compares by
  field, so existing stages do not go stale.
- Where the rule interface lives: the pipeline module links only core and cannot
  see `VocabularyRegistry`, so the runner resolves class names to label ids and
  hands the rule ids, or the interface lives under `workspace/`.
- How rules register beside `Operation` factories whose `create()` returns an
  `OperationPtr`.
- How `ObjectView::measurement` resolves a name asserted by several stages (the
  proposal: producer first, then the most recent asserting stage).
- Which standard measurement kinds the cell record carries besides 4.5: follow the
  other segmenters' `measurements` default.
- Whether `labelledDistance` shares code with `exactDistance` or duplicates the
  envelope pass; sharing is preferred if the argmin fits without slowing the
  distance-only callers.
- The bindings' spelling of `selectsObjects`, `objectRule` and `setStringArray`.
