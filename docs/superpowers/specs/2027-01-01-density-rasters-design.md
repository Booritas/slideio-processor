# Density rasters: `object.density` — design

Date 2027-01-01. Roadmap 2.4 (`docs/roadmap-mcp.md`, the MCP tool `density_map`). Follows
2.1 (`object.neighbours`), 2.2 (`object.relate`) and 2.3 (object merging).

## 1. Intent

Collapse a selection of objects into one small picture: a grid of cells of a chosen size
(about 100 µm in the first use) holding, per cell, how many selected objects lie in it, or
their count per square millimetre, or the sum or mean of one measurement over them. The
grid is written as a persisted raster of the workspace, so that the viewer can show it as
an overview, an agent can read it instead of millions of objects, and a later pixel stage
can read it back into a chain (blur, threshold) at any level.

User decisions (2027-01-01): the agent and the viewer's overview come first, with cells of
about 100 µm; further pixel processing reads the raster back; the density is written
straight from the store by a stage over objects (approach A below), not computed in the
pixel chain.

## 2. Goals, non-goals, anti-goals

Goals: count, count per mm², sum and mean of a measurement per cell; the selection is an
`ObjectQuery` (layer, label, measurement bounds, spatial filters), so a class is selected
as everywhere else; cells sized in micrometres or level-0 pixels; exact by construction;
memory bounded by the cell count and refused above the workspace's memory ceiling; the
raster readable by later stages and exportable as TIFF as any raster.

Non-goals: kernel density or smoothing (a later pixel stage over the raster does it); a
density raster at slide-level resolution from the pixel chain; the MCP tool itself; the
Python bindings and a raster read-back in Python (the bindings follow-up, §11); the
viewer.

Anti-goals: a result that depends on the tile size (there are no tiles here); a grid whose
cells are not aligned to the scene origin (the same cell size must give the same grid on
every run); a silent partial grid when memory runs short.

## 3. Approaches

- **A. A stage over objects writes the grid from the store** (chosen). An object rule,
  `object.density`, run by an object stage that also declares a written raster: one pass
  over the selected objects bins each into a cell, then the grid is handed to the raster
  writer as tiles at the cell's scale, which the writer already accepts (it takes the scale
  from the tile's integers, not from a slide level). Reuses the selection, staleness,
  catalog, pipeline file and, later, the bindings' `ObjectRule`. Costs a small extension of
  the object-rule framework: a rule may write a raster.
- **B. New layer-raster contents (anchor count, measurement sum) plus a block-sum
  operation at a coarse pyramid level.** Fits the pixel chain but no slide level has
  100 µm pixels, so the output would be a slide-level raster of piecewise-constant blocks:
  large, and the wrong shape for an agent. Kept as a possible later addition for smoothed
  maps at slide resolution.
- **C. Let the pipeline change its output geometry (a resample operation), then B.** A
  framework change of weeks for what A gives now. Rejected.

## 4. The framework: an object rule that writes a raster

Today an object stage may not write a raster (`StageRegistry::declare` refuses it) and a
rule sees no raster sink. The changes, all in the engine's rule interface
(`pipeline/object_rule.hpp`), the runner and the registry:

- `ObjectRuleFactory` gains `virtual bool writtenRasterFormat(DataType& type, int32_t&
  planeCount) const` — false by default; `object.density` answers true with `Float64`, 1.
  The catalog's descriptor of a rule gains a member `writesRaster` after
  `correctnessReference`: null, or `{"type": "<dataTypeName>", "planes": n}`.
- `ObjectRule` gains `virtual void finish(RuleContext& context)`, a no-op by default, called
  once after the pass over the selection and before the writers flush. A rule that writes
  a raster hands its tiles to `context.raster()` here.
- `RuleContext` gains `virtual RasterSink* raster() = 0` (null while no writer is bound;
  the runner binds the stage's `RasterWriter` for the pass as it binds the edge writer),
  `virtual Rect64 sceneRect() const = 0` (the scene's level-0 rectangle), and `virtual
  int64_t memoryCeilingBytes() const = 0` (the workspace configuration's ceiling).
- `StageDeclarationView` gains `virtual bool writesAnyRaster() const = 0`.
- `StageRegistry::declare` accepts a written raster on an object stage (the refusal "writes
  a raster; an object stage only annotates" goes). The stage's staleness edges for a
  written raster are the same as a tile stage's: `staleness_edges.cpp` derives them from
  the definition's `writtenRaster()`, not from the stage kind (confirmed).
- The runner's gate for an object stage (SDS 04 §4.4, "The gate") gains, after the rule
  is created: the stage writes a raster only if the rule's factory declares one, and then
  exactly that raster's declared type and plane count (`stage "<name>" cannot run: writes
  raster "<r>", which object.<rule> does not write` / `... object.density writes a raster,
  which the stage does not declare with writesRaster` / `... raster "<r>" is Int32 with 1
  plane; object.density writes Float64 with 1 plane`). An `InvalidArgumentError` here
  becomes a `StageError` as the other cases do.
- The run of an object stage that writes a raster: the raster writer is created as for a
  tile stage (`store.rasters().writerForStage`), bound to the context, the pass runs,
  `rule.finish(context)`, then the flushes: annotations, edges, the raster last (published
  last, as in `runTiles`). A re-run discards the stage's previous raster before the pass,
  as the runner already does for every stage that writes one (`discardPriorOutput`), and
  a failed or cancelled run abandons the writer and leaves the raster unpopulated
  (`recordFailure` discards it): the same rule as a tile stage's, so a Failed density
  stage has no raster and its readers see zero. Only a refusal at the gate leaves the
  previous raster standing. The rule's `apply()` return still feeds
  `objectsAnnotated`/`objectsSkipped`: for `object.density` every binned object counts
  as annotated (it is accounted for in the grid), and the documentation says so.
- The pipeline file already spells `writesRaster` on any stage and carries raster
  declarations; `PipelineFile::fromWorkspace` and `SlideRun` need no change beyond
  accepting the combination (confirmed by a test).

## 5. The rule `object.density`

Parameters (the catalog describes them; all by name):

| key | type | default | meaning |
|---|---|---|---|
| `cellSizeUm` | double | absent | the cell side in micrometres; needs the workspace's pixel size |
| `cellSizePx` | int | absent | the cell side in level-0 pixels, 1 or more |
| `statistic` | enum `Count`, `Density`, `Sum`, `Mean` | `Count` | what a cell holds |
| `measurement` | text | `""` | the measurement `Sum` and `Mean` take; the producer's value, or the one `assertedBy` names |
| `assertedBy` | text | `""` | the stage whose assertion of `measurement` is read; the stage must be named with `dependsOn` |

Refusals (`InvalidArgumentError` naming the rule and the key, as `object.neighbours`
phrases them): both or neither cell size; `cellSizeUm` not finite or not above 0;
`cellSizePx` below 1; `Sum` or `Mean` without `measurement`; `measurement` or `assertedBy`
with `Count` or `Density`; `assertedBy` without `measurement`; at `validate`: `cellSizeUm`
or `Density` when the workspace has no pixel size (`needs the workspace's pixel size`);
`assertedBy` naming an unknown stage or one the stage does not declare with `dependsOn`
(as `labelledBy` in `object.neighbours`, through the same helper where it fits); a grid
above the memory ceiling (§6).

The cell side in level-0 pixels is `c = cellSizePx`, or `max(1, llround(cellSizeUm /
pixelSize))` for `cellSizeUm`. Cells are aligned to the scene rectangle's origin: cell
`(i, j)` covers level-0 pixels `[x0 + i c, x0 + (i + 1) c) × [y0 + j c, y0 + (j + 1) c)`;
the grid has `ceil(W / c)` columns and `ceil(H / c)` rows over the scene's `W × H`. An
object goes to the cell that holds its anchor pixel (`ObjectId::anchorPoint()`), the same
convention as the aggregate's grouping by region (UR-RES-22); an object whose anchor lies
outside the scene rectangle is skipped (`apply` returns false).

A cell's value: `Count` the number of objects; `Density` that count divided by the cell's
area in mm² (`(c · pixelSize / 1000)²`); `Sum` the sum of the measurement over the objects
that have it (an object without the measurement is skipped and counts as skipped); `Mean`
that sum divided by the number of objects that have it. A cell with no object holds 0 for
`Count`, `Density` and `Sum`, and NaN for `Mean` (a mean of nothing is not 0; Float64
carries it, and a later `pixel.math` or threshold treats NaN as it documents). The
measurement is read as `ObjectView::measurement(name)` or
`ObjectView::assertedMeasurement(name, stage)`.

The raster: the stage's written raster, declared by the user as `Float64` with one plane
(the gate refuses anything else). In `finish` the grid is written in tiles of at most
1024 × 1024 cells, each a `BlockView` of level 0 whose `slideRect` is the tile's cells in
level-0 pixels (the last column and row may reach past the scene by less than a cell; the
writer records the raster's own extent). The raster's pixel is one cell; the stored scale
is `c`. A later stage reading it with `readsRaster` and `pixel.from_auxiliary` at a slide
level sees each cell's value over the cell's footprint (the TIFF reader picks the coarsest
page no coarser than the view and page 0 for a finer view; nearest, not interpolated).

**Overview pages.** The raster's pyramid (SDS 03, S43) reduces a float page by the mean
of each 2 × 2 block, and one NaN made the coarse sample NaN, so a `Mean` map's overviews
would be mostly NaN on a sparse grid wider than 512 cells. Decision (the user's,
2027-01-01): the float reducer skips NaN, taking the mean of the samples present that
are not NaN, and NaN only when all of them are. This is a storage change for every
Float16, Float32 and Float64 raster, with its own tests in the pyramid writer's and the
SDS 03 sentence (NaN means "no data" in every float raster); the export's reduced
levels follow storage's rule and change with it. A `Count`, `Density` or `Sum` overview
sample is the mean of its cells, a per-cell average, not a total; the algorithm
document says so.

Sums are accumulated in cursor order, which is the store's id order, so a run is
repeatable; the order of floating-point addition is the one documented property that
depends on the store, not on the objects' geometry.

## 6. Memory

The grid is `columns × rows` cells of 16 bytes (a count and a sum; `Count` and `Density`
allocate the count only, 8 bytes). `validate` refuses a grid whose bytes exceed
`RuleContext::memoryCeilingBytes()`: `object.density: parameter 'cellSizeUm' 1 gives a
grid of 80000 x 60000 cells, 38400000000 bytes, above the memory ceiling of 2147483648
bytes`. At 100 µm a 20 × 20 mm section is 40,000 cells; at 1 µm it is 400 million
cells, 3.2 GB for `Count` and 6.4 GB for `Sum`, both above the default 2 GiB ceiling; at
2 µm it is 100 million cells, at most 1.6 GB, and every statistic fits.

## 7. Documentation

- SDS 03 §storage pyramid (S43): the float reducer skips NaN.
- `docs/requirements.md` 0.37: **UR-SPA-3** (Must), density rasters, with acceptance
  naming the tests; the "Changes" line.
- SDS 04 §4.2 (the object-stage contract: may write a raster), §4.3 (declare no longer
  refuses it), §4.4 (the gate's new cases; the run with the raster flush); SDS 05 (the rule
  interface: `finish`, `raster()`, `sceneRect()`, `memoryCeilingBytes()`, the factory's
  `writtenRasterFormat`, the descriptor member); SDS 06 §6.11 `object.density`; SDS 08 if
  it diagrams the rule interface.
- `docs/algorithms/density.md`: the grid, the anchor convention, the statistics, the
  memory bound, the read-back, with the example of a 100 µm grid.
- `docs/traceability.md` rows; `docs/roadmap-mcp.md` row 2.4 done (and row 2.3's
  "bindings follow" becomes "bindings shipped" in the same commit, the pending tweak).
- The catalog description of `object.density` and its correctness reference (hand-built
  grids over known objects).

## 8. Tests

- `tests/workspace/test_object_density.cpp`: a workspace of known objects (discs at known
  anchors, some measurements), a 1 µm pixel size where needed:
  - `Count` at `cellSizePx` 100: every cell against hand values; an anchor on a cell's
    first pixel and on its last; the last column and row of a scene whose size is not a
    multiple of the cell.
  - `cellSizeUm` 2.5 at pixel size 0.25 → `c` 10; `cellSizeUm` 0.1 → `c` 1.
  - `Density` against count / area; refused without a pixel size.
  - `Sum` and `Mean` of a producer measurement, objects without the measurement skipped
    and counted as skipped; the empty cell NaN for `Mean` and 0 for `Sum`; an asserted
    measurement through `assertedBy` with `dependsOn`, and the refusal without it.
  - Every parameter refusal; the gate's three raster refusals; the memory refusal under a
    configuration with a small ceiling.
  - Re-run replaces the raster; a gate refusal after a good run leaves the previous
    raster; a run that fails in `finish` (through a test seam) leaves the raster
    unpopulated, reading as zero.
  - Read-back: a pipeline stage with `readsRaster` and `pixel.from_auxiliary` at level 0
    writing a second raster, whose pixels hold each cell's value over its footprint; it
    goes stale when the density stage runs again.
  - The catalog descriptor of `object.density` has `writesRaster` `{"type": "Float64",
    "planes": 1}` and that of `object.neighbours` has null.
  - The pipeline file round trip of an object stage with `writesRaster`, and a `SlideRun`
    from it.
  - The other rules refuse a stage that writes a raster (the gate's first case).
- `tests/workspace/test_object_stage.cpp`: the registry accepts a written raster on an
  object stage.
- `tests/storage/test_pyramid_tiff_writer.cpp`: a Float64 page with NaN samples reduces
  to the mean of the rest, and to NaN only where every sample of the block is NaN;
  Float32 and Float16 the same.
- Existing rule tests unchanged.

## 9. My calls

- The rule is an object rule, not a new stage kind: the selection, staleness, catalog and
  pipeline file come for free, and the bindings' `ObjectRule` follows the pattern.
- The anchor pixel, not the centroid, places an object in a cell, for consistency with the
  aggregate's grouping by region; the bias is at most an object's extent.
- `Mean` of an empty cell is NaN; `Sum`, `Count` and `Density` are 0.
- Cells are aligned to the scene origin, not to an ROI; the raster covers the whole scene.
- The raster is `Float64` for every statistic, so one declaration serves all.
- The written tiles carry level 0; the raster's scale comes from the tile geometry.
- The grid is written in 1024-cell tiles so that a large grid never needs one block view.
- A Failed density stage leaves no raster: the runner's existing re-run and failure
  rules, not a new exception for object stages.
- The gate, not each rule, checks the written-raster agreement, so the other rules change
  only by inheriting the defaults.

## 10. Follow-ups

- Approach B's anchor-count raster content, for smoothed maps at slide resolution.
- A `density_map` MCP tool (the server phase).
- The viewer's rendering of Float64 rasters with NaN.

## 11. The bindings follow-up (its own design)

`ObjectRule.density(...)`; `StageDefinition(selects_objects=..., object_rule=...,
writes_raster=...)` (the definition already has `writes_raster`); `describe` showing
`writesRaster`; and a raster read-back into numpy (`Workspace.read_raster(name, ...)`),
which the bindings lack today and which the agent's use needs; the IHC example with a
`--density` option writing `density.tif` through the existing export.

## 12. Left to the builder

The exact refusal texts beyond the shapes above; the helper shared with
`object.neighbours` for the `assertedBy` check; how the test seam makes `finish` fail; the
tile constant's name. `sceneRect()` comes from the workspace's open scene
(`scene()->getRect()`, as `workspace_summary.cpp` reads it): a stage only runs with the
slide open.

## As built

Where the build departs from the text above:

- `RuleContext::sceneRect()` is the scene's rectangle in the coordinates of objects and
  raster tiles, with origin (0, 0) and the scene's size. It is not
  `scene()->getRect()`, whose x and y place the scene in the slide (§5, §12).
- The runner does not reach the factory. `OperationCatalog` gained
  `ruleWritesRaster(name, type, planeCount)`, which answers from
  `writtenRasterFormat` (§4).
- The runner checks the cancellation token again after `finish` (§4).
- A run that fails in `finish` is tested with a test rule in
  `tests/workspace/test_object_stage.cpp`, not with a seam in `object.density`. The
  gate's raster refusals are tested there too, with test rules (§8).
- The test that the registry accepts a written raster on an object stage is in
  `tests/workspace/test_stage_registry.cpp`, not in `test_object_stage.cpp` (§8).
- The `rasterTiff` export took its scale from the level a raster was written at, which
  would have expanded a density grid to the size of the slide. `RasterRegistry` gained
  `writtenScale(raster)`, and the export uses it for a raster coarser than its level, so a
  density grid is exported one sample per cell (§2, §11).
- The new pure virtuals (`StageDeclarationView::writesAnyRaster` and `RuleContext`'s
  `raster`, `sceneRect` and `memoryCeilingBytes`) break a subclass outside the library, and
  the new virtuals on `ObjectRule` and `ObjectRuleFactory` change their vtables; the library
  is pre-release, and the Python bindings subclass none of them, so they need a rebuild
  only (§4).
- `cellSizeUm` and `cellSizePx` declare a default of 0, meaning not given, with an
  inclusive minimum of 0, and `validate`, not `create`, refuses a stage that gives neither.
  The declarations oracle requires the declared defaults to create the rule (§5).
- The follow-up that moved the static raster check into `SlideRun`'s step 1 is done:
  a pipeline file whose object stage and rule disagree on the written raster is refused
  before the workspace is created or opened (`2027-01-01-slide-run-raster-check-design.md`).
  The runner's gate keeps its own check.
