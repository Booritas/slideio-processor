# Layer overlap: `object.overlap` — design

Date 2027-01-01. Roadmap 2.5, per-object part; the match summary (precision, recall, Dice at
a threshold per region) is deferred to roadmap 6.3 by the user's ruling of 2027-01-01.

## 1. Intent

A segmentation is compared with annotations or with another method by asking, per object,
how much of it the other layer covers and which object of that layer matches it best:
intersection over union (IoU), the matched fraction of its own area, the count of overlapping
objects and the coverage of its area by the other layer's union. The figures are measurements
an aggregate query summarises (mean IoU, the share above 0.5), and an optional parent edge
records the best match.

## 2. Goals, non-goals, anti-goals

Goals: a catalog object rule `object.overlap` over any selection against one other layer,
exact on the pixel lattice, with the class filter the other rules offer; stale with either
layer; documented as the other rules are (requirement UR-SPA-4, SDS 04/06/08, an algorithm
page, traceability, the catalog's rule count).

Non-goals: the region-level match report (roadmap 6.3); overlap of a layer with itself
(refused, as `object.relate` refuses the selection's own layer); µm twins (the figures are
ratios and counts; none has a unit); the Python bindings (a later plan, as usual).

Anti-goals: an approximate IoU where an exact one costs nothing more; a pair of large
regions whose overlap needs a grid the size of their box intersection in memory.

## 3. Constraints

- Geometry is integer on the pixel-corner lattice with the even-odd rule
  (`core/geometry.hpp`): a polygon's `area()` equals its pixel count, holes subtracted.
- OpenCV may not be linked (ruling S40). The library's coverage kernel
  (`src/core/detail/coverage.hpp`, data library, not exported) is *conservative*: it marks
  every pixel an edge passes through, so for a polygon with diagonal edges (imported
  annotations keep theirs; simplified outlines have them) its count exceeds the shoelace
  `area()`: a right triangle with legs of 10 has area 50 but covers 55 pixels, and two
  triangles sharing only a diagonal would intersect. The rule therefore counts **pixel-centre
  membership** under the even-odd rule, the test `Polygon::contains` makes, for the
  intersection *and* for both areas, with its own scanline routine in the engine
  (`src/workspace/rules/detail/`): a pixel belongs to a polygon when its centre is inside.
  For lattice-aligned polygons whose outer rings do not overlap, and whose holes lie inside
  their outer ring without overlapping each other, that equals the pixel count and `area()`
  (which subtracts each hole as drawn); for diagonals it is the consistent discrete area, so
  the three ratios (`iou`, `fraction`, `covered`) stay in [0, 1], `count` being a count, and
  a polygon compared with itself has IoU 1 (my call, from the builder check; the denominator is the membership count,
  not `area()`).
- The rule pattern of `object.relate` (`src/workspace/rules/relate.cpp`): `Values` parsed
  at create, `validate` checks the declaration (`readsLayerNamed`, the classifier via
  `workspace/detail/classifier_check.hpp`), `prepare` resolves the layer, `apply` per object
  with `sink.assertMeasurement(id, "<prefix>.<name>", value, unit)` and
  `context.edges().assertParent(child, parent)`; the other layer's objects come from
  `context.objects().query(query.intersecting(box))` with `StageVisibility::CompletedOnly`.
- Cancellation checked among the candidates as `object.relate` does.
- GCC/Clang `-Werror`; no new dependency; the data-only build unaffected (rules live in
  the engine).

## 4. Approaches considered

- **Span intersection at level 0 (chosen).** For a pair (A, B), the window is the
  intersection of their bounding boxes; the centre-membership scanline gives A's runs and
  B's runs per row of that window; the intersection area is the summed overlap of the two run
  lists, exact under the membership rule, with memory proportional to the runs, not the
  window's area. Each object's area is the same routine over its own box. The union needed
  for coverage is the per-row merge of the intersection runs over all candidates. The runs
  of a candidate B are computed over its whole box once and kept in a small cache keyed by
  id, the last few candidates first, as `object.relate` keeps its region indices: a million
  cells against one 100,000-vertex region must not rasterise the region a million times (my
  call, from the builder check; the cache's size is bounded by a run budget, left to the
  builder).
- **Polygon clipping.** Exact too, but the library has no clipper and may not link one;
  a general even-odd clipper with holes is a project by itself. Rejected.
- **A dense local grid.** Simple, but a pair of large regions needs their box intersection
  in memory (a tissue region against an annotation: gigabytes). Rejected.

## 5. The rule `object.overlap`

**Parameters** (`ParameterDescriptor`s as the other rules declare them):

| key | type | default | meaning |
|---|---|---|---|
| `layer` | text | required | the other layer; the stage must list it in `readsLayers`; not the selection's own layer |
| `label` | text | "" | only the objects of this class of `layer` count |
| `labelledBy` | text | "" | the `object.threshold_classes` stage that asserted `label` (needs `label`; `dependsOn` must list it); without it `label` is the object's own label, as in `object.relate` |
| `classMeasurement` | text | "class" | with `labelledBy`, must be "class" (the shared helper's rule) |
| `prefix` | text | "overlap" | measurement prefix |
| `minimumIoU` | real | 0 | the best match counts (and may become the parent) only when its IoU is at least this; 0 to 1 |
| `assignParent` | boolean | false | the best match becomes the object's parent when it has none (as `object.relate`'s `assignParent`, default false here) |

**Per selected object A** (outline non-empty; an empty outline is skipped and not
annotated): query `layer` for the objects whose box intersects A's box, `CompletedOnly`,
class-filtered as `object.relate` filters (the query's label plus `qualifies()` by the
classifier's bin). For each candidate B with a non-empty outline: intersection `I(A, B)` by
span intersection over the window `box(A) ∩ box(B)` at level 0; candidates with `I = 0` are
ignored. Then:

| measurement | value |
|---|---|
| `<prefix>.count` | number of candidates with `I > 0` |
| `<prefix>.iou` | `max_B I / (area(A) + area(B) − I)`; 0 when no candidate |
| `<prefix>.fraction` | `I_best / area(A)`, the best match's share of A; 0 when none |
| `<prefix>.covered` | area of the union over all candidates of `A ∩ B`, over `area(A)`; 0 when none |

All four are always asserted (unit `None`), so an object with no overlap records zeros and
the selection's aggregates are over every object. The best match is the candidate with the
greatest IoU; ties go to the smaller id (as `object.relate` resolves ties). When
`assignParent` is true and the best IoU ≥ `minimumIoU` and A has no parent, the edge
`assertParent(A, B_best)` is written; `minimumIoU` gates only the edge and the "best"
figures: below it, `iou` and `fraction` record 0 and `count` and `covered` stay as computed.

**Validation**: `layer` declared and in `readsLayers`, and not the selection's layer (refusal
`object.overlap: parameter 'layer' is the selection's own layer`); with `assignParent`, `layer`
must be a proper ancestor of the selection's layer, refused as `object.relate` refuses it
(the store accepts a parent from an ancestor layer only; two segmentations compared are
usually siblings, where no edge can be written), with the same treatment of parents left by
unfinished stages; `label`/`labelledBy`/
`classMeasurement` through the shared helper; `minimumIoU` in [0, 1]; `prefix` non-empty.
Refusal texts follow `object.relate`'s shapes (`<rule>: parameter '<key>' <problem>`).

**Staleness**: the stage reads `layer`, so it goes stale with that layer, as with its own
selection's layer; the parent edge follows the rules of `object.relate` (an edge of an
unfinished stage stays; a parent of a complete stage is not replaced).

**Cost**: one box query per object; the membership scanline once over the object's box and
once over the box of each candidate that the run cache does not hold; per candidate the two
run sets are intersected over their common rows and the result is merged into the union. The
runs are held per row. Cancellation is checked between candidates.

## 6. Tests (`tests/workspace/test_object_overlap.cpp`, fixture like `ObjectRelate`'s)

Hand cases on two layers of rectangles: identical squares (iou 1, fraction 1, covered 1,
count 1); half-overlapping squares of equal size (I = half: iou 1/3, fraction 1/2); a square
inside a larger one (fraction 1, iou = ratio of areas, covered 1); two candidates covering
disjoint halves of A (count 2, covered 1, iou from the better one); a square with a hole
against a square covering the hole (the hole is not intersection); touching squares (I = 0,
count 0, zeros); no candidates (zeros); `minimumIoU` gating the edge and the best figures;
`assignParent` writing the edge to the best and not replacing an existing parent; the class
filter through a `threshold_classes` stage; the selection's own layer refused; the other
refusals (`assignParent` with a sibling layer among them); the catalog descriptor; staleness
with the other layer; cancellation; the measurements' names with a prefix; a polygon with
diagonal edges compared with a copy of itself (iou 1, fraction 1, covered 1) and two
triangles sharing only a diagonal (count 0); a many-to-one case (thousands of small objects
against one detailed region) within the test's time, proving the run cache. A large-region case (a 5000 × 5000 region against a
4000 × 4000 one, offset) runs within the test's time and a modest memory (no dense grid).

## 7. Documents

`docs/requirements.md` 0.38: UR-SPA-4 (Must), the Changes entry, the catalog count line
("so the v1 catalog stays at thirty-six operations" as the earlier entries say); SDS 04 (the
object-stage rule list), SDS 06 §6.11 a subsection `object.overlap` after `object.density`,
SDS 08 (class diagram of the rules) if it lists rules by name; `docs/algorithms/overlap.md`
(purpose, the figures, which objects count, parameters, cost, staleness, tests); traceability
rows under UR-SPA-4; README's rule list; roadmap row 2.5 Done (per-object; summary in 6.3)
and row 2.4 "bindings shipped" (the pending tweak).

## 8. Left to the builder

The scanline and span-intersection helpers' names and file (`src/workspace/rules/detail/`,
in the engine, so nothing of the data library needs exporting); the run cache's budget and
eviction; whether A's runs are computed once per object over `box(A)` and clipped per
candidate; the exact refusal texts beyond the shapes above; the fixture's layouts (a sibling
pair and an ancestor pair).

## As built

Where the build departs from the text above, or settles what it left open:

- `label` without `labelledBy` is accepted and means the object's own label, exactly as
  `object.relate` takes it. The table of §5 said that `label` requires `labelledBy`; its
  row is corrected.
- The figures are asserted with `MeasurementUnit::Dimensionless`; the library has no unit
  `None` (§5).
- The run cache is bounded by a budget of rows and runs together, 2²¹ of them, not by a
  number of entries (§4, §8). An entry above the whole budget is computed and not cached, so
  such a region is scanned again for every object that meets it. At 100,000 rows that takes
  about 20 runs per row.
- The refusal of `assignParent` for a layer that is not a proper ancestor follows the text
  of `object.relate` and ends "for the figures alone" (§5).
- An outline that holds no pixel's centre records four zeros. `Polygon` refuses a ring whose
  points lie on one line, so such an outline is a sliver, not a line (§5).
- The class filter and the parent edge moved out of `object.relate` into a helper that both
  rules use, `src/workspace/rules/detail/other_layer.hpp`. The behaviour of `object.relate`
  is unchanged.
