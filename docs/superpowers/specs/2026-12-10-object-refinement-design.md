# Object refinement: `segment.refine_objects` (query-selected objects, per-object chains)

**Date:** 2026-12-10. **Size:** a project. **Status:** draft, for approval.
**Branch:** `feat/object-refinement` from `main` (b0fa110, shape measurements
merged). **Requirement:** UR-SEG-11 (new).

## 1. Intent

A segmentation stage writes objects, and some of what it writes is wrong in a
way the stage cannot see: a clump of touching nuclei the watershed left as one
object, a stained blob that is not a nucleus at all, a gland whose outline
took in its lumen. The owner wants a second pass that revisits the stored
objects one at a time, reads the pixels under each, and improves them. The
example that drives it is nucleus refinement after `segment.watershed`, but
the owner asked on 2026-12-10 that the pass not be tied to it: the objects to
revisit are chosen by an `ObjectQuery` (every object whose compactness is
below a value, say), and what is done to a chosen object is a chain of
ordinary catalog operations the caller writes, not a rule built into the
library.

Today nothing in the library revisits a stored object with pixels. Every stage
is tile-driven; the only per-object hook, `Operation::finishObject`, runs
inside the producer and can shrink or discard an object but not split it. SDS
06 names the gap: a region two nuclei share "remains the one case needing a
post-merge pass the design does not have".

The owner bounded the scope on 2026-12-10: objects of a declared maximum
size, so the pass can be an ordinary tiled operation; split, replace and
remove now, with merge as a named follow-up.

## 2. Goals, non-goals, anti-goals

**Goals**

- A catalog operation, `segment.refine_objects`, that reads an earlier
  stage's objects as pixels and, for each object no larger than a declared
  size, either passes it through unchanged or applies the first **action**
  whose **selection** names it. An action is a chain of catalog operations
  ending in a segmenter, run on the object's own pixels; what the chain
  segments replaces the object: nothing (removed), one piece (replaced), or
  several (split). An action with no chain removes the object.
- Selection by `ObjectQuery`, declared on the stage: any filter the store
  evaluates per object (layer, stage, label, polygon, measurement bounds)
  selects, so the same operation refines nuclei, glands or regions.
- Pieces are stored as ordinary objects with the standard measurements, and
  each stored object of the refined layer carries a derived-from edge to the
  raw object it came from, so a raw primitive layer can be dropped afterwards
  and the lineage still reads.
- Identical results at every tile size (UR-SEG-3), by construction, with the
  same argument `pixel.remove_large_objects` makes.

**Non-goals**

- Merging neighbouring raw objects. A different decision, over pairs; the
  follow-up in §10.
- Editing an earlier stage's objects in place. UR-STG-6 forbids it; the
  refined objects are a new layer.
- Objects larger than the declared size. They get a declared policy (pass
  through, drop, fail) and are never refined.
- A general object-driven executor. Rejected in §4; what this design builds
  does not preclude one later.
- Selection by a pixel statistic the store does not hold. A condition on
  pixels is a measurement the raw stage records (`plane.<i>.mean`, say)
  and the query then bounds; the pixels themselves are read only by actions.

**Anti-goals**

- A result that depends on the tiling, or on which tile sees an object first.
- An action whose outcome depends on a neighbouring object. A chain sees the
  selected object's pixels and background around them, never a neighbour's.
- A split rule that cuts single nuclei. The spike (§3) chose the chain and
  the acceptance rule so that no single nucleus was cut on the test region;
  the design keeps that rule available as an option of an action.

## 3. What the spike found

A throwaway Python script (not kept) read the nuclei of a workspace, chose
candidates from stored geometry, read the slide pixels under each candidate's
bounding box, masked them to the stored outline, and tried marker rules inside
the mask. Test region: a lymphoid aggregate of `JP2K-33003-1.svs` at 0.25
µm/px, 302 nuclei from the bindings' `nucleus_segmentation.py` chain with a
fixed hematoxylin threshold of 0.2. (`CMU-1-Small-Region.svs` at 0.5 µm/px has
7 px nuclei and is not usable for judging.)

| Finding | Carried into the design as |
|---|---|
| Area above 1.8 × the layer's median selected 35 of 302 objects; every one was a clump or a non-nucleus. | A selection is an `ObjectQuery` with an absolute bound the caller passes (`area` at least 1.8 × the median it read from the store). A layer median is a global statistic a tiled run cannot compute without an accumulation pass. |
| Markers from local maxima of (blurred hematoxylin × the object's distance transform), minimum distance 0.4 × nucleus radius, flooded highest-first inside the mask, split 19 of the 35: 17 right by eye, no single nucleus cut, four obvious pairs missed. Hematoxylin alone found more pairs but cut a single nucleus in half; the distance transform alone could not split what the first watershed had already failed on. | The split is a chain the caller writes: a new `pixel.distance_weight` (a plane times the distance transform of its own foreground) then `segment.watershed`, run on the object's pixels with background outside. Blur belongs in the stage's chain ahead of the operation (about 0.3 × the nucleus radius), so the object's block holds nothing but the object. |
| Splits where the cut was as wide as the pieces were spurious; requiring the object to be narrower at the cut than the narrowest piece (ratio 0.85) kept the good ones. | The neck test (§6.4), an optional acceptance rule of an action. |
| The four non-nuclei among the candidates had mean hematoxylin OD 0.24 to 0.32; every nucleus was at 0.47 or more. | A selection bounding `plane.0.mean`, a new measurement kind the raw watershed records when asked (§6), with an action that has no chain. The intensity kinds describe scene channels, not the deconvolved plane, so they cannot express it. |
| Nothing in the catalog asserts edges yet, and a merged object reaches `finishObject` without its join key, so an operation cannot link a piece to its raw object. | The provenance tag of §5.2. |

## 4. Approaches considered

1. **A tiled operation with a halo equal to the declared maximum object
   size, query-selected, with per-object chains (chosen).** The stage reads
   the raw layer as an anchor raster, once for every object and once per
   selection through a query, is restricted to the layer, and runs the
   operation after the chain that prepares the planes. Every object no larger
   than the size lies whole inside the halo'd context of any tile holding one
   of its pixels, so every tile computes the same decision from the same
   pixels. The per-object chain runs on a block cut from the context, as one
   tile that is its own level, so it needs no seams. Reuses the executor, the
   seam merger, restrictions, measurements, finishing and the catalog. One
   operation and three framework extensions.
2. **The same operation with a fixed decision ladder.** The first draft of
   this design: thresholds as parameters (area gate, mean floor) and one
   built-in splitter. Rejected on 2026-12-10 because it ties the library to
   the nucleus case; the owner wants selection by query and the action named
   by the caller. The chosen approach has the same tiling, provenance and
   exactness argument and adds the chain runner and the query binding.
3. **An object-driven executor.** A stage kind that cursors over a layer and
   hands each object, with the scene block under it, to an object operation.
   Tile invariance is automatic and merging could use spatial queries.
   Rejected for now: a new execution path, memory budgeting and progress
   model, catalog kind and bindings, for objects the owner has bounded in
   size. Nothing here precludes it.
4. **A Python script over the cursor and GeoJSON import.** What the spike
   was. Not tile-invariant by contract, not durable as a stage, not on the
   library's performance path. Kept only as the way the rule was found.

## 5. Framework extensions

### 5.1 A layer read as a raster through a query

`StageDefinition` gains an overload `readsLayerAsRaster(const char* binding,
const ObjectQuery& query, LayerRasterContent content)`. The query must have
`layer()`, which is the layer the binding reads; `limit()` and
`StageVisibility::IncludeInFlight` are refused with `InvalidArgumentError`
naming the binding (a limit per tile would drop objects at random, and an
in-flight stage's objects may be retracted). Every other filter applies as
the query states it: stage, label, label filter, attachment, rectangle,
polygon with its predicate, and measurement bounds, under the store's rules
(a bound on a measurement the object lacks fails; a label matches if any
stage asserted it). A measurement name unknown at declaration is accepted: it
selects nothing until a stage records it. The three-argument overload is the
unfiltered query on the layer. `rasterQueryAt(int32_t)` reads a binding's
query back; `rasterLayerAt(i)` stays and equals the query's layer.

The runner builds such a binding's source as reporting's label mask builds
its own: a new core factory `makeFilteredObjectSource(ObjectSource& inner,
const ObjectQuery& filter)` returns an `ObjectSource` whose `query(tile)`
merges the tile's query into the filter (conjunction, the tile's rectangle
intersected with the filter's, an empty intersection yielding an empty
cursor) and whose `count()` does the same; reporting's `QueryObjects` keeps
its value cursor and delegates the merge to it, so the two never drift (the
comment in `object_query.hpp` that names `QueryObjects::merge()` moves to the
new factory). `makeLayerRasterSource(filtered, layer, content)` then
rasterises exactly the selected objects. Every filter is a stored per-object
fact, so every tile agrees on who is selected.

The stage record (SDS 04 §4.2) gains, in each `readsLayersAsRaster` entry, an
optional `"query"` object with the filters by name: `stage`, `label`,
`labelFilter`, `attachment`, `intersecting`, `within` (`predicate` and
`rings`, as the pipeline's polygon is spelled), `atLeast` and `atMost` (name
to value, in the order given). The key is written only when a filter is set,
so every existing record stays byte-identical and `stageRecordVersion` stays
1; a record with the key loads the query back by name through the store's
registries. `sameDeclaration` compares the query by value, bounds as an
unordered set. The stage dependency and the staleness path are the layer's,
unchanged: a `stage` filter names a stage that writes the layer or the query
selects nothing, and a bound's measurement is recorded by such a stage.

Bindings: `reads_layers_as_raster` accepts, in place of a layer name, an
`ObjectQuery` with `layer` set (the existing dataclass; `limit` and
`include_in_flight` refused at declaration). A follow-up in the bindings
repository after the library merges, as §10 says.

### 5.2 Provenance of emitted objects

An object-producing operation may tag each object or fragment it emits with
the **provenance** of the object: the packed anchor (`ObjectId::anchorPacked()`)
of the primitive object it derives from, or -1 for none. The run carries the
tag to the stored object and asserts the derived-from edge.

- `OperationContext::emitSeamFragment` gains an overload with a trailing
  `int64_t provenance`; the five-argument form passes -1. Emitting a whole
  object with a tag goes through a new `OperationContext::emitObject(const
  ObjectRecord&, int64_t provenance)` beside the sink; the tile filter and
  the finisher keep the tag with the record (an internal wrapper, not a field
  of `ObjectRecord`, which is stored and is part of the format).
- `SeamMerger` carries the tag with each fragment. Fragments of one object
  must agree; a disagreement is an `InternalError` naming the join key, since
  the operation that produced them is wrong.
- `ObjectFinishContext` gains `int64_t provenance` (-1 when untagged) and
  `int64_t joinKey` (0 for a whole object emitted without one), so a
  finishing step can see both. Appended fields; the struct is built by the
  framework only.
- `Pipeline::auxiliaryRaster` gains an overload `auxiliaryRaster(const char*
  name, TileRasterSource* source, LayerId layer)` recording the layer behind a
  binding; `StageRunner` passes `definition.rasterLayerAt(i)` for every
  `readsLayerAsRaster`. A new `OperationContext::auxiliaryLayer(const char*
  name)` returns it, or an invalid id.
- The operation names the binding its tags refer to through a new virtual
  `Operation::provenanceBinding() const` (null by default;
  `segment.refine_objects` returns `auxiliaryName`). The run resolves it to
  a layer once, at validation, through the binding's recorded layer, and
  the finishing sink keeps it.
- For every stored object whose tag is not -1, the finishing sink records
  the pair (stored id, tag) in a per-run buffer; `Pipeline::runInto` asserts
  the edges from that buffer after the object sink's flush and before the
  edge sink's, the order it already flushes in, as
  `edgeSink()->assertDerivedFrom(stored id, ObjectId::fromAnchor(
  provenanceLayer, tag))`. Reason for the buffer: `EdgeWriter` commits on
  its own every batch and checks endpoints at commit, while the
  `ObjectWriter` batches independently, so an edge asserted from a worker
  would find its derived object still pending and roll the batch back. The
  buffer is 16 bytes per stored tagged object, outside the memory budget
  and documented as such; a cancelled or failed run discards it. Exactly
  those objects the run stores get an edge: anchored in their tile, admitted
  by the restriction, kept by the finisher. With no edge sink (a directly
  constructed `Pipeline`) nothing is recorded.
- Validation of the layer kinds is `StageRunner`'s, in `prepare()` after
  `pipeline.validate()` and before anything is written (SDS 04 §4.4's
  gate), not `Pipeline::validate()`'s: the pipeline module does not depend
  on storage and a `LayerId` carries no kind, while the runner holds the
  `LayerRegistry`. When a stage's operation returns a provenance binding and
  tags objects (`derivedFromEdges` true), the runner maps the binding to its
  layer through the definition and refuses the run with
  `InvalidArgumentError` naming the stage, the operation, the binding and the
  layers unless the provenance layer is primitive and not dropped and the
  target layer is semantic and not the pixel layer, which is what storage
  accepts for a derived-from edge (SDS 03 §3.6); refusing there beats failing
  at the edge flush. A directly constructed `Pipeline` with an `EdgeSink`
  keeps storage's refusal at flush, documented; with no edge sink nothing is
  recorded and nothing is checked. The operation can switch tagging off
  (§6.1, `derivedFromEdges`) to refine a semantic layer without lineage.
  `Pipeline::validate()` still checks what it can: the binding exists and
  is one `Int64` plane (§6.6).

The `Operation` vtable grows by one appended virtual, as the plan C follow-up
did; there are no published binaries.

### 5.3 A chain evaluated on a block: `pipeline/block_chain.hpp`

An engine class `BlockChain` holds an ordered list of catalog operations and
evaluates them on an in-memory block as if the block were a whole level
seen by one tile.

- Built from the `operations` array of a `PipelineSpec` (`BlockChain::fromJson`
  on the same `{"name", "parameters"}` objects, through
  `OperationCatalog::create`) or from `(name, OperationParameters)` pairs. An
  empty chain is allowed and evaluates to nothing.
- `validate(DataType inputType, int32_t planeCount)` applies the chain rules
  of `Pipeline::validate()` that make sense without a scene: arity, supported
  types, type contract between neighbours, plane counts; and its own: an
  operation with `needsGlobalContext()` is refused (its statistic would be
  per object; a follow-up if wanted), an operation whose factory's
  `isDeterministic()` is false is refused, an operation that produces objects
  may only be last and must be one that writes the region label plane
  (`segment.connected_components`, `segment.watershed`,
  `segment.multiresolution`; a catalog check by name, extended when another
  segmenter writes the plane), and a chain that is not empty must end in
  one. `halo()` is the sum of the operations' halos; `outputType()` and
  `outputPlaneCount()` follow the chain; `workingSetBytesPerPixel()` is the
  largest operation's figure plus the intermediates the chain holds, so a
  caller can declare its scratch.
- `evaluate(const BlockInputs& in, BlockView& out, const CancellationToken&)`
  runs the operations in order. `BlockInputs` carries the input planes at the
  level, the source planes for measurement, the block's rect at the level,
  the level, the level scale and the pixel size. Each operation gets an
  `OperationContext` (through the internal `OperationContextAccess`) whose
  tile rect, halo rect and level rect are all the block: no mask, no
  auxiliaries, null edge and annotation sinks, a discarding object sink and
  a discarding seam-fragment callback (a segmenter emits a fragment for any
  region touching the buffer's edge, level boundary or not, and with a
  zero-halo chain every piece touches it; what the caller consumes is the
  label plane, so the fragments and the records are both discarded). `out`
  receives the last operation's output: for a segmenter, its `Int32` label
  plane, each pixel's 1-based index among the regions it labelled, 0
  elsewhere, before its own finisher runs (so a region the segmenter's
  `minimumAreaPx` would discard is still in the plane; size rules belong to
  the caller, §6.2). Cancellation is checked between operations.

The class is public engine API because an operation in `algorithm/` must not
reach `pipeline/detail`; it is also the natural home for any later
per-object or per-region evaluation. It has no scene, no tiling and no
budget: the caller owns the block and declares its size.

## 6. The operation: `segment.refine_objects`

Joint, every type, one `Int32` output plane (each tile pixel's 1-based index
among the tile's emitted regions, 0 elsewhere, as the other segmenters write),
produces objects, halo `maximumObjectSizePx` plus the largest action chain's
halo on every side. Its input planes are what the stage's chain prepared
(for H&E, blurred hematoxylin and eosin density from
`pixel.stain_deconvolution` and `pixel.gaussian_blur`; for fluorescence, a
blurred nuclear channel); an action chain receives all of them. The scene
channels behind input planes 0 to 2 are measured for the intensity kinds,
at most three, as `segment.connected_components` measures (not from plane 1
as the watershed does: here plane 0 is an ordinary input). Nothing with a
halo may follow it in the chain, the rule `Pipeline::validate()` already
applies to every producer.

**A measurement of the chain's planes.** The intensity kinds describe the
scene's channels (SDS 06 §6.7), never a chain plane, so a condition such as
"mean hematoxylin density under the object" cannot be stored today. A new
kind `MeasurementKind::PlaneMean`, spelled `PlaneMean`, records
`plane.<i>.mean` for each of the segmenter's input planes at the analysis
level (NaN skipped, `double`), by every segmenter that takes a measurements
selection, through the shared finish step. It is not in the standard
selection and never in the default, so no existing output changes; a caller
names it. The raw watershed stage in §7 selects it so that the junk
selection can bound `plane.0.mean`, the blurred hematoxylin density the
spike measured. The partials cross seams as the intensity means do.

The raw objects come from the auxiliary raster named by `auxiliaryName`, which
must be `LayerRasterContent::ObjectAnchor` of the raw layer (`Int64`, -1 where
no object covers), read through the unfiltered binding. A **raw object** in a
tile's context is the set of context pixels sharing one anchor value, whatever
`mask()` says of them: as for every operation, a restriction never alters
pixels, only emission (SDS 05 §5.5), so an object straddling an ROI edge is
refined on its whole pixel set and its pieces are then kept or dropped by
their anchors, which is what the whole-image reference of §8 computes. Under
the §7 layout the layer mask admits every raw pixel anyway. The object's
pixels are 4-connected by construction except where the rasterisation at a
coarse level separates them; §6.3 says how the parts are emitted.

Each **selection** is another `ObjectAnchor` raster of the same layer, bound
through a query (§5.1). A raw object is in a selection when the selection
raster holds its anchor at any of the object's pixels: when the raw layer was
segmented at a finer level than the run's, the pixel its anchor maps to can be
another object's.

### 6.1 Parameters

| Key | Type | Default | Range and meaning |
|---|---|---|---|
| `auxiliaryName` | string | `""` | not empty: the binding of the raw layer's unfiltered anchor raster |
| `maximumObjectSizePx` | int | 64 | 1 to 4096: the declared size; an object whose bounding box is wider or higher is oversize |
| `oversizeObjects` | string | `"Keep"` | `"Keep"`, `"Drop"` or `"Fail"`: pass an oversize object through unchanged, leave it out, or fail the run with a message naming the operation, the anchor and the size |
| `actions` | string | `"[]"` | a JSON array of actions (§6.2), applied in order; the first whose selection names an object is the one applied; empty passes every object through |
| `derivedFromEdges` | bool | true | tag emitted objects with their raw object's anchor (§5.2); false emits untagged objects, for a raw layer that is semantic |
| `measurements` | string | every kind | as `segment.connected_components`; the pieces are measured by this operation, never by a chain's segmenter |
| `minimumAreaPx` | int | 0 | at least 0, square level-0 pixels: as `segment.watershed`, applied by the finisher to every emitted object |
| `targetLayer` | string | absent | as the other producers |

Typed factory `makeRefineObjects(const RefineObjectsParameters&)` in
`segment.hpp`, a parameters class with one setter per key and `addAction(const
RefineAction&)`, following `WatershedParameters`; `RefineAction` has
`select(const char*)`, `addOperation(const char* name, const
OperationParameters&)`, `minimumPieceAreaPx(int64_t)` and
`maximumNeckRatio(double)`, and the factory spells the actions into the
`actions` JSON so by-name and typed creation agree. By name, an unknown key, a
wrong type, an out-of-range value or malformed `actions` throws
`InvalidArgumentError` naming the key and, for an action, its index. The
enumeration `OversizeObjects` is spelled as its enumerators.

### 6.2 Actions

```json
[ { "select": "junk" },
  { "select": "clumps",
    "operations": [ { "name": "pixel.distance_weight",
                      "parameters": { "maximumDistancePx": 40 } },
                    { "name": "segment.watershed",
                      "parameters": { "minimumMarkerDistancePx": 4,
                                      "maximumMarkerSpacingPx": 64 } } ],
    "minimumPieceAreaPx": 30,
    "maximumNeckRatio": 0.85 } ]
```

| Key | Type | Default | Meaning |
|---|---|---|---|
| `select` | string | required | a selection binding (§5.1) |
| `operations` | array | `[]` | a `BlockChain` (§5.3), in the pipeline spec's spelling; empty removes the object |
| `minimumPieceAreaPx` | int | 0 | a piece of smaller area (level pixels) is absorbed into the neighbouring piece sharing the longest 4-boundary, ties to the piece whose first pixel is earlier in row-major order, until none remains |
| `maximumNeckRatio` | double | 1 | 0 to 1: with two or more pieces, the object is kept whole unless it is at most this fraction as wide at the cut as its narrowest piece (§6.4); 1 accepts every split |

An action's chain receives the operation's input planes, so its first
operation must accept their type and count; `BlockChain::validate` checks it
at the operation's validation.

### 6.3 What one tile does

For each raw object with at least one pixel in the tile rect:

1. **Extent.** The object is **oversize** when any of its pixels lies on the
   context's border or its bounding box in the context exceeds the size in
   width or height. By `oversizeObjects`: Keep emits it unchanged (step 6
   with the whole object as the one piece), Drop emits nothing, Fail throws.
   An object touching the level's edge is bounded by the level, as its
   rasterisation is, so every tile agrees.
2. **Select.** The first action, in order, whose selection raster holds the
   object's anchor at any of the object's pixels. No action: the object is
   emitted unchanged (step 6).
3. **Block.** The object's bounding box grown by the action chain's halo,
   clipped to nothing (the halo'd context holds it, §6.5). The block's planes
   are the operation's input planes under the object's pixels and the type's
   zero (background) elsewhere; the source planes likewise. The chain
   evaluates on the block with the block as its level.
4. **Pieces.** An empty chain: no pieces. Otherwise the pieces are the
   4-connected parts of (label plane ∩ the object's pixels), each part a
   piece of its own even where the segmenter gave two parts one label;
   pixels the segmenter left at 0 belong to no piece. Pieces below
   `minimumPieceAreaPx` are absorbed as §6.2 says; a piece with no neighbour
   is kept. With two or more pieces the neck test (§6.4) runs; failing it
   keeps the object whole.
5. **Outcome.** No pieces: the object is removed, nothing emitted. One or
   more: each is emitted in step 6.
6. **Emit.** Each piece (or the whole object) is traced by the shared tracer
   into rings, mapped to level 0, measured over planes 1 to 3 by this
   operation, and emitted: whole when it does not touch the tile rect's edge,
   else as seam fragments. The join key of a **piece**, and of an object
   emitted **unchanged** that is not oversize (no action, neck test failed,
   absorbed into one piece), is the packed level-0 corner of its first pixel
   in row-major order of the run's level ((y << 31) | x), which every tile
   computes alike (the object is whole in the context) and which differs
   between all of them (pixel sets of different raw objects are disjoint in
   the anchor raster). Not the raw anchor: when the raw layer was segmented at
   a finer level, a raw anchor can be the corner of a pixel the raster gives
   to a neighbour, whose piece would share the key and join it across a seam
   at some tile sizes only. An **oversize** object kept reaches beyond the
   context, so no tile can compute a first pixel for it: its key is its raw
   anchor with bit 62 set, which every tile reads alike and no pixel corner
   reaches (a packed level-0 point stays below bit 62). The provenance tag is the raw anchor
   when `derivedFromEdges` is true. Only pixels of the tile rect are traced;
   the context beyond it serves the decision alone.

A raw object rasterised at a coarse level into several 4-connected parts is
emitted part by part, each traced on its own, under the object's first-pixel
key when unchanged (the parts share it; they never touch, and the merger joins
only fragments with overlapping contact on a seam line, so they stay separate
objects with one provenance in the tiled run and in the whole-image reference
alike) and
under the piece rule when refined (the block holds every part; the chain
labels them as it labels anything else).

Holes: a raw object's holes are its rasterisation's; the pieces keep them, and
the finisher's measurement plan removes hole rings unless `Holes` is selected,
as for every segmenter. A chain that labels only part of the object (a
stricter threshold) leaves the rest unassigned: the pieces are what it
labelled, which is the replace case.

The run counts removed objects, objects kept whole (pieces absorbed into one,
or the neck test failing) and oversize objects, dropped or kept, as the
dropped pixels of `segment.watershed` are counted: the operation reports them
through `OperationContext::countRemovedObjects()`, `countKeptWholeObjects()`
and `countOversizeObjects()`, each object once, by the tile holding its first
pixel (an oversize object, the level pixel of its raw anchor) where the
restriction admits it, so the counts are tile-invariant; `Pipeline`,
`StageRunner` and `SlideRunResult` expose them beside the dropped-pixel count.

### 6.4 The neck test

Let `d` be the exact Euclidean distance transform of the object's own mask
(every pixel outside the object background), after small pieces are
absorbed. A piece's **width** is 2 × the maximum of `d` within the piece.
For two 4-adjacent pieces *i* and *j*, the **cut length** is the smaller of
two counts: the pixels of *i* 4-adjacent to a pixel of *j*, and the pixels of
*j* 4-adjacent to a pixel of *i*. The split is accepted when, for every pair
of adjacent pieces, cut length ≤ `maximumNeckRatio` × the narrower of the
two widths. One piece, or pieces of which no two touch, pass; a ratio of 1
accepts every split. For example, a disc of radius 9 cut through its centre
has a cut of 17 against a narrower half about 16 wide and is kept whole at
0.85, while two such discs joined by a neck 2 pixels high pass at ratios
down to about 0.1.

The test is per pair, not over the whole cut set at once (a controller
ruling of 2026-12-11). The first draft took 2 × the median of `d` over the
cut pixels as the neck width; along a cut the median of the object's
distance transform measures about half the cut's length, so overlapping
discs could never fail at the default 0.85 and the spike's intent, the
object narrower at the cut than its narrowest piece, was lost.

### 6.5 Why it is exact at any tile size

The halo is *S* + *h*, with *S* = `maximumObjectSizePx` and *h* the largest
action chain's halo. For a tile pixel in a raw object of bounding box at most
*S*, every pixel of the object lies within Chebyshev distance *S* − 1 of it
and the object's block within *S* + *h* − 1, so the block lies inside the
context clear of its border: every tile holding any of the object's pixels
sees the same pixel set, the same selection rasters under it and the same
plane values (the chain ahead has its own halo), and steps 2 to 5 are
functions of those alone, with every tie broken by level coordinates and
the block chain deterministic by the catalog's contract (§5.3 refuses a
nondeterministic operation). An object of larger extent either shows its
full bounding box, exceeding *S*, or touches the context's border; either
way every tile calls it oversize. Pieces are then regions with
tile-independent join keys, and the seam merger assembles them as it
assembles watershed basins. The remaining hazard is the one UR-SEG-8 records
for watershed, ties at the meeting of basins, which the flood's fixed order
settles; the tiling-invariance suite is the evidence.

### 6.6 Memory and validation

Working set per pixel of the halo'd context: the object label and the piece
label as `int32`, the tracer's arrays, declared as `segment.watershed`
declares its 288 and measured by the meter. Per-tile scratch: one block at a
time, (*S* + 2*h*)² pixels times the input planes at the chain's widest type,
the distance transform as float and the chain's `workingSetBytesPerPixel()`,
computed by the factory from the parameters, plus the usual 16384. The
auxiliary rasters' buffers are the framework's.

`validate()` refuses, naming the operation and where it applies the action's
index: more than three measured planes;
an `auxiliaryName` or a `select` that is empty or unbound, or bound to a
raster that is not one `Int64` plane; a `select` whose `auxiliaryLayer()`
differs from `auxiliaryName`'s when both are known; what `BlockChain::validate`
refuses for each action's chain against the operation's input type and plane
count. The layer-kind rule of §5.2 is `StageRunner`'s.

## 7. The stage, as a caller declares it

```
workspace: nuclei_raw   primitive layer   (segment.watershed writes it, with
                                           measurements="Area,Perimeter,Shape,
                                           PlaneMean": plane.0.mean is the
                                           blurred hematoxylin density)
           nuclei       semantic layer    (this stage writes it)

stage "nuclei_refined":
  readsLayerAsRaster("all",    nuclei_raw, ObjectAnchor)
  readsLayerAsRaster("junk",   ObjectQuery().layer(nuclei_raw)
                                 .measurementAtMost("plane.0.mean", 0.40),
                               ObjectAnchor)
  readsLayerAsRaster("clumps", ObjectQuery().layer(nuclei_raw)
                                 .measurementAtMost("compactness", 0.70)
                                 .measurementAtLeast("area", 1.8 × median),
                               ObjectAnchor)
  restrictToLayer(nuclei_raw)
  writesLayer(nuclei)
  pipeline: stain_deconvolution → gaussian_blur(σ ≈ 0.3 r)
            → segment.refine_objects(auxiliaryName="all",
                 maximumObjectSizePx=6 r, oversizeObjects="Keep",
                 actions=[ {select: "junk"},
                           {select: "clumps",
                            operations: [distance_weight(maximumDistancePx=r),
                                         watershed(minimumMarkerDistancePx≈0.4 r,
                                                   maximumMarkerSpacingPx=6 r)],
                            minimumPieceAreaPx≈0.3 × median,
                            maximumNeckRatio=0.85} ],
                 measurements="Area,Perimeter,Shape,IntensityMean")
```

In the bindings, once they follow:

```python
ws.declare_stage(StageDefinition(
    "nuclei_refined", spec,
    reads_layers_as_raster={
        "all":    ("nuclei_raw", LayerRasterContent.ObjectAnchor),
        "junk":   (ObjectQuery(layer="nuclei_raw", at_most={"plane.0.mean": 0.40}),
                   LayerRasterContent.ObjectAnchor),
        "clumps": (ObjectQuery(layer="nuclei_raw", at_most={"compactness": 0.70},
                               at_least={"area": 1.8 * median_area}),
                   LayerRasterContent.ObjectAnchor)},
    restrict_to_layer="nuclei_raw", writes_layers=("nuclei",)))
```

Changing the two queries and the chain refines another layer with the same
operation: glands whose `smoothness` is high re-segmented by a stricter
threshold and `segment.connected_components`, say. A later merge action gets
a selection the same way.

Re-running the raw stage marks the refined stage stale through the layer-read
path (SDS 04 §4.5). Dropping `nuclei_raw` afterwards leaves `nuclei` and its
derived-from edges intact (UR-STG-12). A raw object with no derived object was
removed.

### 7.1 `pixel.distance_weight`

A small new PerChannel operation: each plane is replaced by the plane times
the exact Euclidean distance transform of its own foreground (a sample
neither 0 nor NaN, `pixel.distance_transform`'s rule), the distance clamped
at `maximumDistancePx` (1 to 4096, default 64; the halo), output `Float32`.
It is what the spike's surface was, on any plane; outside an action it is an
ordinary chain operation. Tile invariance follows from
`pixel.distance_transform`'s.

## 8. Verification

- `BlockChain`: construction from JSON and pairs; validation refusals (global
  context, a producer not last, a non-labelling producer, a type the first
  operation rejects, a nondeterministic operation); evaluation of a pixel
  chain equals the same operations through a one-tile `Pipeline`; each of the
  three segmenters on a block writes the label plane with every region it
  labelled, those touching the block's edge and those its own finisher would
  discard included, and its fragments and records go nowhere; cancellation
  between operations.
- `PlaneMean`: `plane.<i>.mean` equals the mean of the segmenter's input
  plane over the object's pixels, NaN skipped, across a seam as within a
  tile; absent from the standard selection; every existing measurement
  output byte-identical when it is not selected.
- Query-bound rasters: a binding declared with a query rasterises exactly the
  selected objects at every tile size; `limit` and `IncludeInFlight` refused;
  the record round-trips the query and `sameDeclaration` ignores bound order;
  a record without the key is byte-identical to today's;
  `makeFilteredObjectSource` merges every filter (a test per filter) and
  reporting's label mask gives the same masks as before through it.
- `segment.refine_objects` unit tests on synthetic anchor and selection
  rasters: an object in no selection passes through unchanged; an empty
  chain removes; a chain that labels two discs joined by a thin neck splits
  them into the expected pieces; a single disc with a bright texture stays
  whole by the neck test; a piece below `minimumPieceAreaPx` is absorbed into
  the right neighbour; a chain that labels only part of the object replaces
  it by that part; the first matching action wins; each `oversizeObjects`
  policy; by-name creation, parameter round trip including `actions`, the
  typed factory agreeing with it, and refusals; validation refusals of §6.6.
- `pixel.distance_weight`: equals the plane times the brute-force clamped
  distance; tiled output equals one tile.
- Tiling invariance (UR-QA-3 style): a synthetic layer of clumps, singles,
  pale blobs and one oversize object, with two selections and two actions,
  refined at three tile sizes including one smaller than the largest clump,
  yields identical objects, measurements, join results and derived-from
  edges, and equals a whole-image reference computed by the same rules in one
  block.
- Provenance: a piece merged across a seam gets exactly one derived-from edge
  to its raw object; an untagged run asserts none; a layer with more
  refined objects than one edge batch holds commits every edge (the buffer
  of §5.2); `StageRunner` refuses a tagged stage whose provenance layer is
  semantic or whose target layer is primitive, before writing anything;
  disagreeing tags across fragments are an `InternalError`.
- Join keys: an oversize object kept under `"Keep"` and spanning several
  tiles leaves as one object at every tile size; a coarse-level raw object
  in two parts leaves as two objects with one provenance, tiled and whole
  alike.
- Restriction: an object straddling an ROI edge is refined on its whole
  pixel set, and the pieces kept are those anchored inside the ROI.
- Workspace: the two-stage layout of §7 on a synthetic scene; dropping the
  raw layer keeps the refined objects and edges; re-running the raw stage
  marks the refined stage stale; a selection naming a measurement no stage
  recorded selects nothing and the run completes.
- Real data, recorded in the design's amendments rather than asserted by a
  test: the lymphoid region of §3 through the bindings' example, compared
  with the spike's counts.

## 9. Documentation and traceability

- `docs/requirements.md` 0.23: **UR-SEG-11 (Should)** — refinement of stored
  objects: a stage shall be able to revisit the objects of an earlier stage
  selected by an object query, with the pixels under them, and replace each
  object no larger than a declared size by what a caller-declared chain of
  operations segments within it (none, one or several objects), with the
  result identical at three tile sizes and each refined object linked to its
  source by the derived-from relation. Acceptance: the tests of §8.
- SDS 01: `makeFilteredObjectSource`. SDS 04: `readsLayerAsRaster` with a
  query, the record's `query` key, `StageRunner` passing the layer, building
  filtered sources and checking the layer kinds. SDS 05: `BlockChain`, the
  provenance tag on emission, the per-run edge buffer in `runInto`, the
  finish context's new fields, `auxiliaryRaster` with a layer,
  `Operation::provenanceBinding`. SDS 06: §6.7 gains the two operations
  (parameters tables in §6.2, working sets in the table, the exactness
  argument) and the `PlaneMean` kind with its names, §6.10's catalog grows
  to twenty-nine and lists the merge follow-up under what v1 does not do.
  SDS 08: the class diagram.
- `docs/traceability.md`, `docs/project.md`'s document list.

## 10. Follow-ups, named

- **Merge.** Two raw objects that are fragments of one nucleus (a thin gap
  from a threshold) joined into one. Works on pairs within the halo; needs
  its own criterion (gap width against the pieces' widths, surface
  continuity across the gap) and a join key for the union. An action kind of
  this operation, decided when it is wanted.
- **Bindings.** After the library merges: `reads_layers_as_raster` taking an
  `ObjectQuery`; an `Action` helper that spells the `actions` JSON; the docs
  list the new spellings; `examples/nucleus_segmentation.py` gains an
  optional third stage as in §7, reading the median area from the store. Pin
  bump in the same PR.
- **Global-context operations in a chain.** A per-object Otsu, say, as an
  accumulation over the block. Refused in v1.
- **Objects larger than the declared size.** If refining them is ever
  wanted, approach 3 of §4 is the route.

## 11. Calls made after the builder check

From the first check (the fixed-ladder draft), still standing:

- The layer-kind rule lives in `StageRunner`, not `Pipeline::validate()`,
  and covers both ends of the edge (§5.2). Reason: the pipeline module has no
  layer kinds; the runner is the gate that already refuses a run before
  writing.
- A restriction never cuts a raw object's pixel set; it governs emission
  only (§6). Reason: SDS 05 §5.5's principle for every operation, and the
  whole-image reference stays mask-free.
- The tag is unpacked with the (y << 31) | x rule of `ObjectId`; the
  provenance layer is resolved once at validation from the binding and
  cached by the finishing sink. Reviewer's reading, adopted. (The earlier
  high-bit join key is gone: a piece and an unchanged object key on their
  own first pixel, an oversize object kept on its raw anchor with bit 62 set,
  §6.3; final review, 2026-12-11.)

From the rework of 2026-12-10 (query selection, per-object chains), mine:

- Selection lives on the stage as query-bound rasters, not in the operation's
  parameters. Reason: the store evaluates the query, every tile agrees, and
  the operation stays ignorant of measurements and layers.
- An action's chain consumes the segmenter's label plane, not its emitted
  records. Reason: the pieces must be pixel sets to clip, absorb and
  neck-test; re-rasterising polygons would be lossy and slow.
- The block is the chain's whole level, filled with background outside the
  object. Reason: no seams inside an action, and the anti-goal that a
  neighbour never influences an outcome.
- The pieces are re-measured by `segment.refine_objects`; a chain
  segmenter's `measurements` is ignored. Reason: one measurement plan per
  stored layer.
- `pixel.distance_weight` rather than a plane-multiply operation. Reason: the
  distance transform is PerChannel and replaces its plane, so a multiply
  would need a plane the chain does not have; one operation says what the
  spike's surface is.

From the second check (this draft), mine; the owner may veto the first:

- A new measurement kind, `PlaneMean` (`plane.<i>.mean`), opt-in. Reason:
  the reviewer showed the intensity kinds measure scene channels only, so
  the spike's removal finding (pale non-nuclei by hematoxylin density) had
  no route into a selection. The alternative was to drop that case from v1
  and select junk by geometry alone.
- Derived-from edges are buffered per run and asserted in `runInto` between
  the object flush and the edge flush. Reason: `EdgeWriter` commits batches
  on its own and checks endpoints at commit, so an edge asserted from a
  worker would name a derived object still pending in the object writer.
- `Operation::provenanceBinding()` returns the binding's name instead of a
  `provenanceLayer(context)` returning a layer. Reason: the runner checks
  the layer kinds in `prepare()` with no context in hand; a name it can map
  through the definition.
- An object emitted unchanged keys on its raw anchor; only pieces key on
  their first pixel. Reason: an oversize object has no first pixel any tile
  can see; the anchor is under every tile, as the watershed's anchor-seeded
  basins already rely on.
- `BlockChain` discards a segmenter's seam fragments and records instead of
  treating a fragment as an error. Reason: a segmenter emits a fragment for
  any region touching the buffer's edge, and with a zero-halo chain every
  piece does.
- The operation does not refuse a successor itself; `Pipeline::validate()`'s
  existing rule (no operation with a halo after a producer) applies.

## 12. Left to the builder

The internal wrapper that carries the tag through the tile filter and the
finisher; the `BlockChain` context plumbing through `OperationContextAccess`;
the exact placement of the flood and tracer code shared with
`segment.watershed`; the working-set figures, measured; the neck test's form
with more than two pieces (§6.4); the catalog's label-plane check (a name
list or a factory property); the record's `query` spelling in detail; test
fixtures; doc-comment wording.
