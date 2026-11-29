# Tissue detection: simplified outlines and small-hole removal — design

| | |
|---|---|
| **Date** | 2026-11-29 |
| **Operation** | `segment.tissue_detect` |
| **New parameters** | `simplifyTolerancePx` (analysis-level pixels), `minimumHoleAreaPx` (square level-0 pixels) |
| **Requirements** | UR-SEG-4 (note), new UR-SEG-10, UR-SEG-7, UR-QA-3 |
| **Status** | Draft for owner review |

## Intent

`segment.tissue_detect` traces every tissue region along pixel edges at the
analysis level. The outline is a staircase whose steps are one analysis pixel,
and every speck of glass inside the tissue that survives the closing becomes a
hole. Both cost vertices that carry no shape information, and those vertices
are paid for twice:

- **In the viewer.** The exported GeoJSON is loaded whole; a region of half a
  million vertices makes panning and zooming slow.
- **Downstream.** A stage restricted to the tissue layer builds a mask for every
  tile it runs on (`makeLayerMaskSource`, `flow.hpp`). Each tile fetches and
  decodes every tissue polygon whose bounding box meets it and rasterises all of
  its edges (`coverage.cpp`, the loop over every ring and edge). One large
  region meets nearly every tile, so the cost grows as *tiles × vertices*.

The owner wants simplified polygons stored, so that the viewer, the export, the
restriction masks and every later query get the reduced geometry.

### Measured on the owner's single-level brightfield test slide (2026-11-29)

A single-level slide, so tissue was traced at level 0: the worst
case for vertex density. Simplification was done with shapely's
topology-preserving Douglas–Peucker as a stand-in for the algorithm specified
here; mask cost by a throwaway benchmark that imports each GeoJSON into a store
and calls the production `makeLayerMaskSource(...)->fillMask()` single-threaded
over the run's 1,316 tiles of 256 × 256.

| Tissue polygons | Vertices, all regions | Largest region | Largest region's area change | GeoJSON | Restriction mask, whole slide |
|---|---|---|---|---|---|
| as traced | 557,780 | 524,240 | — | 7.4 MB | 14.4 s CPU, worst tile 25.9 ms |
| tolerance 1 px | 127,899 | 116,372 | 0.11 % | 3.1 MB | 5.1 s, worst tile 9.4 ms |
| tolerance 2 px | 76,934 | 68,321 | 0.31 % | 2.2 MB | 3.4 s, worst tile 6.8 ms |

The largest region has 10,513 holes holding 88 % of its vertices. Dropping holes
under 256 px² as well, at tolerance 2 px, leaves 24,790 vertices (21× fewer).
The whole nucleus run on that slide took 217 s CPU (15.1 s wall, 24 cores), so
the restriction was about 7 % of it as traced and about 2 % at tolerance 1 px.

## Goals

1. Two opt-in parameters on `segment.tissue_detect`:
   - `simplifyTolerancePx` — Douglas–Peucker tolerance, in analysis-level pixels;
   - `minimumHoleAreaPx` — holes with a smaller area are removed, in square
     level-0 pixels.
2. The stored object is the simplified one: the export, the viewer, queries and
   restriction masks all see it.
3. The simplified polygon is always a valid polygon for this library (below),
   with the object's identity unchanged.
4. Results stay deterministic and invariant to the tile grid and worker count
   (UR-QA-3).
5. With both parameters at their defaults, results are bit-identical to today
   and pipeline files and workspaces are unchanged (no stage turns stale).

## Non-goals

- Smoothing into curves (Chaikin, splines). It produces off-lattice vertices,
  which `Polygon` cannot hold.
- Simplification for any other operation. `segment.contours` and
  `segment.connected_components` could take the same parameters later through
  the same helper; not in this change.
- The `tiles × vertices` growth of the restriction path itself (decode once per
  run, clip per tile). A separate ticket; this change shrinks the vertices, it
  does not change the scaling.
- Changes to the operation's raster output (the 255/0 plane). It stays the
  traced mask; objects and raster may then differ by up to the tolerance.
- Python example flags (`tissue_detection.py`, `nucleus_segmentation.py`).
  A follow-up in slideio-processor-python; the bindings already pass any
  parameter by name.

## Anti-goals

What would make this a failure even if it ran:

- A simplified polygon that crosses itself, lets a hole cross or leave its
  outline, or lets two outer rings cross: the even-odd rasteriser would then
  silently invert regions of tissue.
- An object whose id changes when the parameters are set (its anchor moves),
  breaking the store's identity contract.
- Results that depend on the tile size or the number of workers.
- A slow-down the user did not opt into: with defaults, nothing new may run.

## Approaches

Considered in conversation on 2026-11-29:

1. **Export-only simplification** (a tolerance on `ExportSpec::geoJson`). Store
   exact; reversible; no re-run. Rejected: it does nothing for restriction masks
   and later stages, which is half of the owner's reason.
2. **Parameters on `segment.tissue_detect`, applied when each object is
   finished.** Chosen. The object is complete there — merged from its seam
   fragments — so the result cannot depend on the tile grid, and the per-object
   hook (`Operation::finishObject`) already exists and already removes holes for
   other segmenters.
3. **A standalone geometry operation.** Rejected: operations are raster chains
   evaluated per tile; a polygons-in, polygons-out stage is a new kind of
   operation in the pipeline model, much machinery for one transform.

## Behaviour

### Parameters

| Key | Type | Default | Range | Recorded in the bag |
|---|---|---|---|---|
| `simplifyTolerancePx` | double | 0 (off) | finite, 0 to 64 | only when > 0 |
| `minimumHoleAreaPx` | int | 0 (keep all) | 0 to 2^53 | only when > 0 |

- C++: `TissueDetectParameters::simplifyTolerancePx(double)` and
  `TissueDetectParameters::minimumHoleAreaPx(int64_t)`, checked by
  `makeTissueDetect()` like the existing ones; out of range throws
  `InvalidArgumentError` naming the parameter, never the value.
- **Units.** The tolerance is in analysis-level pixels, the same unit as
  `closingRadiusPx`, so 1 means "remove the staircase" at every level; it is
  converted to level-0 pixels with the analysis level's scale. The hole bound is
  in square level-0 pixels, the same unit as `minimumRegionAreaPx`, so a bound
  means the same tissue area at every level.
- **Recording only when set** keeps today's bags byte-identical, so existing
  pipeline files and workspaces stay current — the pattern of watershed's
  `unreachedForeground`.

### Order inside `finishObject()`

For each object, after its rings are normalised and `area`/`perimeter` applied
(as today):

1. **Holes.** Remove every hole ring whose own area (shoelace, level-0) is below
   `minimumHoleAreaPx`. A hole of exactly the bound is kept, matching
   `minimumRegionAreaPx`, whose bound is inclusive.
2. **Simplify** every remaining ring with tolerance
   `simplifyTolerancePx × levelScale` level-0 pixels (below).
3. **Measure again**: `area` and `perimeter` (and their `.um2` / `.um` forms)
   are recomputed from the stored, final geometry.
4. **Filter**: an object whose final area is below `minimumRegionAreaPx`, or
   whose area before simplification (after step 1, before step 2) is below
   `minimumHoleAreaPx`, is discarded. With the hole bound 0, this is today's
   rule ("an object whose final area is below …"); with tolerance 0 it equals
   `max(minimumRegionAreaPx, minimumHoleAreaPx)` on the final area.

Removing holes raises an object's area; simplification may move it slightly
either way. Step 4 sees both.

**Islands in removed holes.** A piece of tissue lying inside a hole is a
separate object, the island. When its hole is removed, the island would sit
inside its parent and its area would be counted twice. Step 4's bound removes
it automatically, with no search across objects. The island lies strictly
inside the hole's ring, so its area is smaller than the hole's area. A removed
hole is below `minimumHoleAreaPx`, so its island is too, and is discarded. The
hole bound is applied to the area before simplification, so simplifying the
island's outline cannot lift it past the bound (it would survive and be counted
twice with its parent). An island whose hole is kept is unaffected, because the
bound applies to area and such an island can be larger than the hole bound. The documented side effect: a
standalone region smaller than the hole bound, in no hole, is discarded as
well. For tissue detection that is glass or debris. *(Owner's decision,
2026-11-29.)*

### The simplification

Douglas–Peucker per ring, made topology-preserving. The guarantees, which the
tests check, are:

- **Subset.** Every output vertex is an input vertex of the same ring, in the
  same cyclic order. Vertices stay on the integer lattice.
- **Error bound.** Every removed vertex lies within the tolerance (Euclidean,
  level-0 pixels) of the output segment that replaced it.
- **Fixed vertices.** These are always kept:
  - each ring's topmost-leftmost vertex (smallest y, then smallest x). This
    keeps `Polygon::anchor()` — and with it the object's id — unchanged, gives
    each ring a deterministic starting point, and is what the
    `FinishingSink` debug assertion (`anchor` unchanged) checks;
  - every vertex whose coordinate occurs more than once in the polygon, within
    one ring or across rings: the points where a ring touches itself or a hole
    touches its outline. Moving away from such a point would open or cross the
    contact.
- **Validity.** The output satisfies `Polygon`'s own rules (each ring at least 3
  vertices, not collinear, no repeated closing vertex, ring 0 an outer ring)
  and, beyond them: no ring crosses itself or another ring; rings meet only at
  fixed vertices; each hole stays inside the region it was inside. Where a
  candidate shortcut would break this, the span is split at its farthest vertex
  and both halves are simplified again (the usual recursive refinement), until
  every shortcut is safe — at worst the ring is kept as traced.
- **No collapse.** A ring is never reduced below a triangle of positive area.
  If its simplification cannot keep one, the ring is kept as traced.
- **Normalised form kept.** By the time `finishObject()` runs, every ring is in
  the run's normalised form (`ringsAreNormalised`, `fragment_merge.cpp`): a turn
  at every vertex, each ring starting at its topmost-leftmost vertex, holes
  ordered by first vertex. The output must be in the same form. A vertex subset
  can leave three kept vertices collinear, so a final pass removes every kept
  vertex without a turn and re-sorts the holes. The topmost-leftmost vertex is
  never collinear (it is an extreme point), so the anchor survives. A contact
  vertex that the pass removes from one passage of a ring stays a vertex of the
  other passage or ring; the contact becomes a vertex lying on an edge, which is
  still a touch, not a crossing, and the validity check must accept it. *(Call
  made after the builder check.)*
- **Determinism.** The result is a function of the input polygon and the
  tolerance only: no dependence on thread, allocation or hash order. Ties (two
  vertices equally far from a chord) go to the earlier vertex in ring order
  from the fixed starting vertex.

Because it runs on the finished object, whole or merged, the input is the same
whatever the tile grid, so tile invariance follows; the tests check it all the
same (UR-QA-3).

### Consequences the documentation must state

- **Restriction masks follow the simplified outline.** Tissue within the
  tolerance of the traced edge may fall in or out of a later stage's
  restriction. The restriction already widens by half an analysis-level step
  (`StageRunner::prepare`), which the mask source rounds up to whole pixels of
  the consuming stage's level, and the rasteriser is conservative. So at
  tolerance ≤ 0.5 nothing traced is lost, and above it the band that may be lost
  is at most `tolerance − 0.5` analysis pixels wide. The SDS states this as a
  bound; the real margin is usually larger. *(Call made after the builder
  check.)*
- **Raster and objects may disagree** by up to the tolerance, the raster plane
  being the traced mask. The raster also keeps holes that the objects lost.
- **Neighbouring regions may overlap slightly.** Each object is simplified on
  its own, so two regions that touch at a corner, or lie within the tolerance
  of each other, may overlap or cross by up to the tolerance. A point where two
  objects touch is not fixed, because one object cannot see the other.
  Restriction masks are unaffected, since their coverage is a union of polygons
  (`layer_sources.cpp`). Summed areas may count the overlap twice. That is at
  most a band as wide as the tolerance along such contacts, which is
  negligible against tissue areas. Keeping regions disjoint would need a step
  that simplifies all of a layer's objects together after the stage. That is
  out of scope; a separate design would cover it if ever needed. *(Owner's
  decision, 2026-11-29.)*
- **Measurements describe the stored shape**, not the traced one; with the
  parameters off they are what they are today.

## API and contract changes

- **`Operation::finishObject()` contract (operation.hpp).** Today it "may add or
  remove measurements and remove hole rings; it must not change the outer ring".
  Relax it to: it may also replace any ring with a valid ring of a subset of its
  vertices, provided the polygon stays valid and its anchor (`Polygon::anchor()`)
  and layer are unchanged. A relaxation for implementers; callers of finished
  records lose nothing (seam merging is already done). Not a breaking change.
- **`ObjectFinishContext` gains `double levelScale`** (the analysis level's
  scale, level-0 pixels per level pixel), appended after `level`, filled by the
  executor from the level selector. It has a default member initialiser of
  `1.0`, so existing aggregate initialisers (`{0.0, 0}` in
  `test_measurement_finish.cpp`, the one in `tests/algorithm/support/harness.cpp`,
  and any out-of-tree caller) keep compiling and mean level 0. A tissue
  operation with `simplifyTolerancePx > 0` that receives a `levelScale` that is
  not finite or not positive throws `InternalError` instead of silently skipping
  the simplification. Tests at analysis levels above 0 set the field through the
  harness. Appending to the end of a struct passed by reference keeps existing
  readers' offsets, so no `BREAKING_CHANGES` entry is needed. *(Call made after
  the builder check.)*
- **`TissueDetectParameters`** gains the two setters; the by-name factory reads
  the two keys.

## Requirement and design-document changes

- **New UR-SEG-10 (Should)** — Tissue regions' outlines shall be simplifiable to
  a caller-given tolerance and their holes below a caller-given area removable,
  with the simplified polygon valid, its identity unchanged and the result
  invariant to tiling. *Acceptance:* on a staircase outline, tolerance 1 removes
  every staircase vertex not fixed; a hole one square pixel below the bound is
  removed and one at the bound kept; the tile-invariance tests pass with both
  parameters set.
- **UR-SEG-4** — a note that the stored contour is the traced one unless
  UR-SEG-10's simplification is requested.
- **Requirements version** 0.17 → 0.18, with a change-log line.
- **SDS 06** (algorithm): the two rows in the `segment.tissue_detect` parameter
  table; a subsection on the simplification and its guarantees; the working-set
  note (below).
- **SDS 05** (pipeline) or wherever `finishObject` is described: the relaxed
  contract and `levelScale`.
- **segment.hpp**: `makeTissueDetect()` doc — the order of finishing, units,
  the restriction and raster consequences.

## Performance and memory

- With both parameters 0, no new work runs (checked by a test that the object
  reaching the sink is the same instance path as today, or by timing parity — the
  builder's choice).
- Simplification is per object at finish time, single-threaded per object;
  objects finish concurrently as today. Target: the largest region of that slide (524,240
  vertices, 10,513 holes) simplifies at tolerance 1 in well under the tissue
  stage's own time on that slide (6.3 s wall today). The gate report records the
  measured figure.
- Working memory is proportional to the object's vertex count (the input copy,
  the kept flags and the segment index used by the crossing checks). It is per
  object, not per pixel, so `workingSetBytesPerLevelPixel` does not change; the
  SDS notes the per-object figure.

## Tests

- **Unit tests of the simplifier** (a detail helper with its own tests):
  - a staircase ring at tolerance 1 keeps only its fixed and corner vertices;
  - the error bound holds for every removed vertex (brute-force check);
  - output is a vertex subset in cyclic order; anchor unchanged;
  - fixed vertices kept: a ring touching itself at a point; a hole touching its
    outline at a point;
  - a narrow hole close to the outline, and two holes close together, at a
    tolerance larger than their gap: no crossing, holes stay inside;
  - a tiny ring that would collapse is kept as traced;
  - determinism: the same input twice, and the same ring rotated so its vertices
    start elsewhere, give the same output;
  - a validity checker used by all of the above (segment–segment intersection,
    brute force) — independent of the simplifier's own index.
- **Operation tests** (`segment.tissue_detect`):
  - defaults: objects bit-identical to today on the existing fixtures, and the
    bag has neither key;
  - hole bound: below removed, equal kept, `area` recomputed;
  - region filter applied after hole removal and simplification (an object just
    below `minimumRegionAreaPx` as traced that crosses it once holes are removed
    is kept);
  - islands: a region with a small hole that holds an island. With the hole
    removed, the island is discarded and the parent's area counts it once. With
    the hole kept, the island survives. A standalone region below the hole bound
    is discarded, and one at the bound is kept;
  - the bound in force is the larger of the two: hole bound above the region
    bound and below it, both ways;
  - measurements recomputed from the stored geometry, `.um` forms included;
  - tile invariance: the same slide at two tile sizes and two worker counts gives
    identical objects with both parameters set;
  - parameter validation: negative, NaN, infinite, above 64, by name and by
    setter;
  - an analysis level above 0: the tolerance scales with the level.
- **Real slide** (env-gated, as `WatershedModel.RealSlideDrop`): on a slide named
  by an environment variable, simplified output valid, anchors unchanged and
  tile-invariant; the vertex count and time recorded in the gate report. No slide
  name in committed files.

## Left to the builder

- The crossing-check structure (grid, R-tree, sweep) and the exact refinement
  loop, within the guarantees above.
- Where the simplifier lives (`src/algorithm/detail/` or `src/core/detail/`) and
  whether it is shaped for reuse by other segmenters later.
- How `levelScale` reaches the executor's `FinishingSink`.
- The form of the "no new work at defaults" check.

## Calls made in this design, for review

1. **Measurements describe the stored, simplified shape.** The alternative —
   measure the traced shape, store the simplified one — keeps today's numbers
   but makes the CSV disagree with what the viewer shows.
2. **Tolerance in analysis-level pixels, hole bound in square level-0 pixels**,
   following `closingRadiusPx` and `minimumRegionAreaPx` respectively.
3. **Holes removed before simplifying; region filter after both.**
4. **Hole bound inclusive** (a hole of exactly the bound is kept), like the
   region bound.
5. **Tolerance capped at 64 analysis pixels.** Beyond that the result stops being
   an outline of the tissue; the cap can be raised later without breaking anyone.
6. **Topmost-leftmost vertex of every ring fixed**, not only ring 0's, for
   determinism and a simple rule.
7. **Restriction loss above tolerance 0.5 accepted and documented** rather than
   guaranteed away (a guarantee would need an outward-only simplification, which
   costs vertices and is a different algorithm).
8. **The finishObject contract is relaxed**, not bypassed with a
   tissue-specific path, so other segmenters can adopt the helper later.
9. **The output keeps the run's normalised ring form** (collinear vertices
   removed after simplifying, holes re-sorted).
10. **`levelScale` defaults to 1.0**, and a bad value throws when simplification
    is on, so it never silently switches off.

Owner's decisions (2026-11-29):

- Islands in removed holes are discarded through the hole bound, applied to
  the area before simplification (ruling R11; with tolerance 0 this is
  `max(minimumRegionAreaPx, minimumHoleAreaPx)`). Standalone regions below the
  hole bound go too.
- Slight overlaps between neighbouring regions, up to the tolerance, are
  accepted and documented.
