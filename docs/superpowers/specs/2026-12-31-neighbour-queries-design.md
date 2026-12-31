# Neighbour queries: `object.neighbours` (roadmap 2.1) — design

Date 2026-12-31. Library only; the bindings follow in their own short design.

## 1. Intent

A pathologist's spatial questions start with neighbours: how many lymphocytes lie within
10 µm of a tumour cell, how far the nearest stromal cell is, which cells touch. The roadmap's
row 2.1 asks for the nearest-neighbour distance and the count of neighbours within a radius,
per object and recorded as measurements, so that `object.threshold_classes`, `object.score`,
the aggregate queries and the agent's `summarise_objects` can work on them like on any other
measurement. CellProfiler's MeasureObjectNeighbors is the reference the roadmap names.

The user decided (2026-12-31): **the distance between two objects is edge to edge**, the
smallest distance between their outlines, zero when they touch or overlap. The centroid
distance is recorded as a companion figure. The relation runs through the store's R-tree,
as the roadmap foresaw, not through a tile operation.

## 2. Goals, non-goals, anti-goals

Goals:

- One object rule, `object.neighbours`, run by an object stage over a selection of objects.
  For each selected object it finds the objects of a pool within a radius and records the
  count, the touching count, the nearest edge distance and the centroid distance to that
  nearest object.
- The pool is the selection's own layer by default; it can be another layer, and it can be
  narrowed to the objects carrying a label a named stage asserted (the TIL case: the
  lymphocytes among the cells, classified by an earlier stage).
- The same answer whatever the tiling of the stages that produced the objects: the rule
  reads stored polygons, never tiles.
- Staleness, re-runs, cancellation, progress, the catalog description and the bindings'
  `StageDefinition` with an object rule all come from the object-stage framework unchanged.

Non-goals:

- Neighbour *graphs* (edges between objects stored as relations), angles between neighbours,
  Voronoi or Delaunay neighbourhoods, k nearest neighbours for k > 1. Each can follow as a
  parameter or a rule once a use asks for it.
- Parallel object stages. Object stages run single-threaded today; this rule does not change
  that.
- A tile operation that rasterises objects (roadmap row 2.2's distance-to-boundary may want
  one; this rule does not).

Anti-goals:

- A result that depends on the order objects are visited, on the tile size of the producing
  stage, or on the halo of anything. The rule must be a pure function of the stored polygons
  and the parameters.
- A neighbour relation defined by centroids when the user asked for edges.

## 3. Constraints

- Public headers: no `std::optional`, no `std::string` in the ABI (the existing check).
- Rules live in `workspace/rules/`, read parameters through `detail::BagReader`, and are
  registered by `registerBuiltinRules()` beside `object.threshold_classes` and
  `object.score` (SDS 06 §6.11).
- Every value a rule reads must lie on a staleness edge: a layer the stage declares with
  `readsLayer`, a stage it declares with `dependsOn`, or the selection's own layer.
- Measurement conventions: lengths in level-0 pixels (`MeasurementUnit::Pixels`) with a
  `.um` twin in micrometres when the pixel size is known, as `measurement_finish.cpp` writes
  `perimeter` and `centroid.x`; counts `Dimensionless`.
- Documents: short declarative sentences, no em-dashes; every statement true of the code.
- Tests: GoogleTest, under `tests/workspace/`; one build or test process at a time.

## 4. What exists, and the gap

- `ObjectQuery::intersecting(Rect64)` runs through the R-tree over object bounding boxes
  (`object_rtree`, `query_builder.cpp`); its contract returns at least every object whose
  geometry overlaps the rectangle, possibly more. A radius query is therefore "the object's
  box grown by the radius, then an exact filter".
- `RuleContext::objects()` gives a rule the store's `ObjectSource`; `ObjectView::record()`
  gives the selected object's `Polygon` (rings with holes, integer level-0 vertices),
  bounding box and measurements; `AnnotationSink::assertMeasurement` records a value with a
  unit. `object.score` already runs one spatial query per selected object.
- `Polygon` has `boundingBox()`, `centroid()` (integer), `contains(Point64)`, ring access.
  It has no distance to another polygon. That is the one piece of geometry to write.

## 5. Approaches considered

**How the relation is computed.**

1. **An object rule over the store's R-tree (chosen).** Per object one R-tree query and an
   exact polygon distance per candidate. Reuses the object-stage machinery; nothing new in
   the tile pipeline; distances exact to the polygon vertices.
2. A tile operation over a rasterised label image with a halo of the radius, as
   `segment.expand_cells` works. Tile-invariant by construction but rasterises what the store
   holds as polygons, needs a halo and seam logic, and rounds distances to pixels. Rejected.
3. A store query function that computes neighbours on demand and records nothing. Cheapest,
   but the roadmap asks for measurements, and only measurements feed the rules, the scores
   and the aggregates. Rejected; the aggregates already summarise the recorded figures.

**What distance means.**

1. **Edge to edge (chosen).** What "within 5 µm" means on a slide; CellProfiler's count within
   a distance uses it by expanding the objects. Zero when the outlines touch or overlap.
2. Centroid to centroid. Cheap and well defined, but a large and a small cell touching are
   many micrometres apart by it. Kept as a companion figure for the nearest object, not as
   the relation.

**How the pool is narrowed to a class.**

1. **By a label and the stage that asserted it (chosen).** `threshold_classes` asserts each
   class as a label; `ObjectQuery::label` filters on the effective label set. The stage name
   puts the classifier on the staleness graph; the label is resolved in `prepare`, after the
   classifier ran, so a class registered by the same pipeline file is found.
2. By a bin index of an asserted `class` measurement, as `object.score` reads it. More exact
   about which stage's value is read, but a pathologist names the class, not its bin.
   Rejected for the first version; the label route is one parameter and reads naturally.

## 6. Design

### 6.1 The rule

`object.neighbours`, `src/workspace/rules/neighbours.cpp`, registered in
`builtin_rules.cpp`. Parameters, read with `detail::BagReader`:

| Key | Type | Default | Meaning |
|---|---|---|---|
| `radiusPx` | double | required | the neighbourhood radius in level-0 pixels; finite and above 0 |
| `layer` | string | `""` | the pool's layer; empty means the layer the stage selects; otherwise a layer the stage declares with `readsLayer` |
| `label` | string | `""` | when set, only pool objects that `labelledBy` put in this class count |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class; required when `label` is set, refused when it is not; must be declared with `dependsOn` |
| `classMeasurement` | string | `"class"` | the measurement `labelledBy` asserted with the bin index, as `object.score` reads it |
| `prefix` | string | `"neighbours"` | the start of the measurement names, `<prefix>.<figure>`; non-empty, no dot at the end |

`validate`: the parameters; `layer`, when set, is declared with `readsLayer` and exists in
the workspace (as `object.score` checks `cells`); `labelledBy`, when set, is declared with
`dependsOn`, exists, and is an `object.threshold_classes` stage whose `classes` array holds
`label` (read through `context.stageRule()`, as `object.score` reads the classifier's
`cutoffs`); refused by name otherwise, with the class names the stage does have. `label`
without `labelledBy` and `labelledBy` without `label` are refused by name. As built: an
empty `classMeasurement` is refused, as in `object.score`; with `label` set, a
`classMeasurement` other than `class` is refused too, because the classifier asserts only
`class` and another name would count 0 without an error; and existence is checked before the
`readsLayer` or `dependsOn` declaration. The messages
follow `score.cpp`'s pattern: the parameter, what it names and what is missing.

`prepare`: resolves the pool's `LayerId` (the selection's layer when `layer` is empty) and,
when `label` is set, its bin index in the classifier's `classes` and the `LabelId` through
`context.labels().find()`. A label the vocabulary does not hold means the classifier never
produced that class: the pool is empty, every count is 0 and no distance is recorded. That is
a true answer, not an error; it is documented. As built: every object then gets count 0 and
touching 0, no distances are recorded and the store is not queried.

**The class filter is exact to the stage (my call after the builder check).** `ObjectQuery::label`
is existential over every stage's assertions, so it alone would count an object another
classifier or a producer labelled with the same name, off the staleness edge. The rule uses
the label query only to narrow the candidates, and then accepts a candidate C only when
`view(C).assertedMeasurement(classMeasurement, labelledBy)` equals the bin index of `label`
(a class value is its bin by `floor`, as `object.score` reads it). This needs no new
interface and keeps every value read on a staleness edge.

`apply`, per selected object O with a non-empty geometry (an empty geometry is skipped and
returns false):

1. Grow O's bounding box by `floor(radiusPx) + 1` on every side (as built: `intersecting` may leave out an object whose box only touches the grown box, so `ceil` alone misses a neighbour at an integer distance equal to the radius) and query
   `ObjectQuery().layer(pool).intersecting(box).visibility(CompletedOnly)`, plus
   `.label(labelId)` when set.
2. For each candidate C with `C.id() != O.id()`, in this order (as built): reject when C's
   geometry is empty or the distance between the two bounding boxes exceeds `radiusPx`; with
   a class filter, drop C unless the classifier's asserted bin matches; otherwise compute the
   edge distance d (6.2). The box test comes before the class check because it reads nothing
   from the store. Count C
   when d ≤ `radiusPx`; count it as touching when d = 0; keep the smallest d and the candidate
   that gave it, ties broken by the smaller `ObjectId` so the companion figure is
   deterministic.
3. Assert on O, `Dimensionless`: `<prefix>.count` and `<prefix>.touching`. When the count is
   above 0: `<prefix>.distance`, the smallest d, in `Pixels`, and `<prefix>.centroidDistance`,
   the distance between O's and that neighbour's area-weighted, unrounded centroids (the
   same arithmetic `measurement_finish.cpp` records as `centroid.x` and `centroid.y`, moved to
   a shared internal helper so the figure agrees with the CSV; not the integer
   `Polygon::centroid()`), in `Pixels`; each with
   a `.um` twin in `Micrometres` when `context.pixelSizeMicrometres()` is known, the value
   times the pixel size. When the count is 0 the two distances are not recorded (absent), so a
   threshold rule on them skips the object as missing.
4. Return true.

The cancellation token is checked in every `apply`. The rule holds no state across objects
beyond the resolved ids and the pixel size.

Visibility is `CompletedOnly`, as in `object.score`: a pool object of a stage still running
is not a neighbour.

### 6.2 Edge distance between two polygons

`src/workspace/rules/detail/polygon_distance.hpp` and `.cpp`, internal:

```cpp
/// The smallest distance between the outlines of a and b, in the polygons' units;
/// 0 when they touch, cross or one lies inside the other. Every ring counts, holes
/// included: an object inside another's hole is as far as the hole's edge.
/// As built: infinity when either polygon is empty.
double edgeDistance(const Polygon& a, const Polygon& b);
/// The smallest distance between two axis-aligned boxes; 0 when they overlap or touch.
double boxDistance(const Rect64& a, const Rect64& b);
```

`edgeDistance`: if any vertex of a lies inside or on b, or any vertex of b inside or on a, the
result is 0 (one inside the other, touching, or crossing). The point-in-polygon test is the
helper's own, on the lattice vertex itself with the boundary counted as inside;
`Polygon::contains` tests the pixel centre (v + ½) and would put a vertex just outside a
diagonal edge inside it, a false touch (my call after the builder check). Otherwise the result is the
minimum over all pairs of edges (one from each polygon, every ring) of the segment-to-segment
distance, which is 0 when the segments intersect. The segment distance is the standard one:
the minimum of the four point-to-segment distances, or 0 on a proper intersection. All
arithmetic in `double` on the integer vertices; the result is exact to floating-point
rounding, with no tolerance. Complexity O(n·m) per pair; cells have tens of vertices and a
cell has tens of candidates, so an object costs microseconds to a millisecond.

Two polygons whose vertices do not enter each other but whose edges cross (a thin spike
through a side) get 0 from the segment intersection test. Two polygons that share an edge
or a vertex get 0. A degenerate ring with fewer than two points contributes its points as
zero-length segments.

### 6.3 Units and names

Distances are level-0 pixels, the polygons' units. With a known pixel size the `.um` twins
are the pixel values times the pixel size, exactly as `measurement_finish.cpp` writes
`perimeter.um`; the CSV exporter already pairs `n` and `n.um` into one column with the unit
(`reporting/detail/columns.cpp`). `radiusPx` is in level-0 pixels like every radius in the
catalog; the examples convert from micrometres.

### 6.4 Complexity and memory

Per selected object: one R-tree query over a box of (w + 2r) × (h + 2r) and one polygon
distance per candidate that survives the box test. No per-object memory beyond the
candidate cursor. A slide with a million cells at a 10 µm radius visits a few tens of
candidates per cell: minutes, single-threaded, bounded like `object.score`. A radius far
larger than the cells makes every object a candidate of every other within it; the manual
says so and the rule does not cap it (the requirements fix no limits).

### 6.5 What this is not

The band of `segment.expand_cells` says where a cell's outline is; this rule says what lies
beyond it. A cell layer produced by expansion has cells that touch along their shared
borders, so `touching` counts the cells that share a border and `distance` is 0 for them;
the interesting figures there come from a labelled pool (the lymphocytes among the cells)
or from a nucleus layer. The algorithm document says this with an example.

## 7. Verification

`tests/workspace/test_object_neighbours.cpp`, with the fixtures of
`test_object_score.cpp` (a store, a selection layer, hand-written polygons, a stage with an
object rule, the runner):

- `polygon_distance` unit tests: two squares 3 px apart (3), diagonal corners (√2·k),
  touching along an edge (0), sharing a vertex (0), one inside the other (0), crossing (0),
  an object inside another's hole (the distance to the hole's ring), a spike through a side
  (0), a vertex just outside a diagonal edge (the small positive distance, not 0),
  symmetry `edgeDistance(a, b) == edgeDistance(b, a)`.
- Hand-laid scene: five squares at known distances; radius 2, 3 and 10 give the counts, the
  touching counts and the nearest distances by hand; the companion centroid distance for the
  nearest; the object itself never counts; an isolated object gets count 0 and no distance.
- Units: with a pixel size of 0.5 µm the `.um` twins are half the pixel values; without a
  pixel size no twin is written.
- A labelled pool: a `threshold_classes` stage asserts two classes; `label` + `labelledBy`
  count only one class; an object carrying the same label from another stage is not counted;
  a label nobody carries gives count 0 everywhere; a `labelledBy` whose `classes` lack the
  label, or that is not a `threshold_classes` stage, is refused before the run; staleness
  when the classifier re-runs.
- Another layer as the pool: nuclei around cells, `layer` set; a cell's own nucleus is a
  touching neighbour (distance 0), documented.
- Refusals before the run: `radiusPx` 0, negative, NaN; `layer` not declared with
  `readsLayer`; `labelledBy` not declared with `dependsOn`; `label` without `labelledBy` and
  the reverse; an empty `prefix`, a `prefix` ending in a dot; unknown keys through the
  declarations oracle.
- Against brute force: a random scene of 300 convex polygons; every figure equals an all-pairs
  computation with the same `edgeDistance`, so the R-tree query and the box pruning drop
  nothing.
- A stage over a store produced through the runner at two tile sizes gives identical
  neighbour figures (the polygons are identical by the segmenters' own guarantee; this pins
  that the rule adds no dependence).

## 8. Documentation and traceability

- `docs/algorithms/neighbours.md` (new): the relation, the figures, the units, choosing the
  radius, the labelled pool with the TIL example, what touching means for an expanded cell
  layer, complexity.
- SDS 06 §6.11: a subsection `object.neighbours` in the format of `object.score`; SDS 07
  where the measurement twins are described, if a sentence is needed.
- Requirements: a new section 9c "Spatial relations" with UR-SPA-1 (the neighbour figures,
  edge to edge, pool and label, units, staleness) and "Changes in 0.34"; traceability rows for
  the new test file; roadmap row 2.1 marked done, and row 1.5's "bindings and the example
  follow" updated to done.
- The catalog description and `correctnessReference` of the rule name the algorithm
  document.

## 9. Left to the builder

- The exact wording of refusal messages, following `score.cpp`.
- Where the shared unrounded-centroid helper lives (an internal header the engine library
  resolves, as `detail::BagReader` is shared).
- Whether the brute-force test's random polygons are convex hulls of random points or
  jittered regular polygons.
- The internal layout of `polygon_distance.cpp` (a segment helper, ring iteration).

Follow-up: refuse a `labelledBy` stage that classified a layer other than the pool.
Today every count is then 0 without an error. A refusal needs the rule to know the
classifier's selection layer, which the public interface does not expose today.

## 10. Bindings follow-up (not this design)

`ObjectRule.neighbours(radius_px, layer="", label="", labelled_by="", class_measurement="class", prefix="neighbours")`
in `slideio_processor/stages.py` beside `threshold_classes` and `score`; an example or an
extension of `ihc_scoring.py` that records, for each cell, the neighbours of a class.
