# Shape measurements: `compactness` and `smoothness` on every object

**Date:** 2026-12-10. **Size:** a small change. **Branch:** `feat/shape-measurements`
from `feat/multiresolution-segmentation` (3d574c4), merged after it.

## Intent

The owner wants to read a compactness figure off the objects that
`segment.multiresolution` emits, to compare it across objects and tune the
operation's weights (`colourWeight`, `compactnessWeight`, `scale`). The merge
criterion already applies Baatz & Schäpe's compactness and smoothness terms;
what is missing is the figures on the objects.

## Goals, non-goals, anti-goals

- **Goal:** every segmenter's objects can carry two dimensionless shape
  figures, the same two the multiresolution merge evaluates, selectable like
  every other measurement.
- **Non-goal:** a merge history per region (seeds absorbed, last fusion
  factor); that needs merge-time state and a region key at finish, and is not
  wanted now.
- **Non-goal:** filtering objects by shape; the figures are read by whoever
  consumes the objects (viewer, Python, export).
- **Anti-goal:** figures that differ from what the merge saw. For
  `segment.multiresolution` the recorded values must equal the merge's own
  terms.

## Approaches considered

1. **A shared `Shape` measurement kind computed from the finished outline**
   (chosen). Two quotients of figures the finish step already has; every
   segmenter gets them; no state, no memory declarations. For
   `segment.multiresolution`, which keeps holes and does not simplify its
   outlines, the ring perimeter is the merge's pixel-edge perimeter times the
   level scale and the area is the pixel count times its square, so both
   ratios equal the merge's terms exactly; the scale cancels.
2. **Merge-time aggregates kept by the multiresolution operation** and
   attached at finish. The only route to figures the outline cannot reproduce,
   but it needs a region key on the finish context, declared state and seam
   handling; for the two figures wanted it yields the same numbers. Rejected
   as three to four times the work for nothing extra now.
3. **A single `circularity` (4πA/P²).** A monotone transform of compactness
   with no smoothness; it does not map onto the two weights being tuned.
   Rejected.

## The design

- `MeasurementKind::Shape`, spelled `Shape` in the `measurements` parameter,
  last in enumerator order (value 8), so the existing values are unchanged. Member of `standard()` (so it is on
  by default for every segmenter, like every kind) and of `geometryOnly()`.
- Records two values, both `MeasurementUnit::Dimensionless`:
  - `compactness` = perimeter / √area, Baatz & Schäpe's l/√n: 4 for a
    square, growing with irregularity.
  - `smoothness` = perimeter / (2·(boxWidth + boxHeight)), Baatz & Schäpe's
    l/b with b the bounding box's perimeter: 1 for any axis-aligned
    rectangle.
- Both from the object's finished outline, in level-0 pixel figures:
  perimeter is the length of every ring (holes included), area subtracts
  holes, the box is the rings' bounding box. The uncalibrated figures are
  used, so calibration never changes the values. They are computed whether or
  not `Area`, `Perimeter` or `BoundingBox` are selected, from the geometry.
- Degenerate objects: area 0 or an empty box record 0 for the affected
  figure, as the region graph's own terms do.
- Where: the shared finish step in `src/algorithm/detail/measurement_finish.cpp`,
  after the area/perimeter rules have applied (hole removal, simplification),
  so a segmenter that simplifies measures the outline it emits.
- No bindings code change: the bindings pass `measurements` as a string. Their
  docs listing the spellings gain `Shape`.
- Docs: requirements UR-SEG-5 gains the two figures (0.22); SDS 06 §6.10's
  measurement table gains the row; `measure.hpp` and the segmenters' parameter
  docs that enumerate kinds; `segment.multiresolution`'s doc says the figures
  equal the merge's terms.

## Verification

- `MeasurementFinish` unit tests on synthetic outlines: a 10 × 10 square gives
  compactness 4 and smoothness 1; a 1 × 10 bar gives 22/√10 and 1; a square
  with a square hole gives perimeter-with-hole over √(area without hole); the
  kind left out records neither name; calibration leaves the values unchanged.
- `Multiresolution` parity: the supplied-partition reference test already
  computes every region's exact n, l and box; assert that each emitted
  object's `compactness` and `smoothness` equal l/√n and l/b of its region
  to 1e-9 relative, at the analysis level the test uses. The existing
  tiling-invariance tests cover seam-merged objects once `expectSameObjects`
  compares the new values.

## Left to the builder

Exact helper placement in the finish step, test fixture reuse, and the
wording of the doc comments.

## As built

`Shape` is the last enumerator, value 8, so no existing value moved, and it is
in both the standard and the geometry-only selections. The bindings' docs list
no spellings, so nothing changes there. The measurement table is in SDS
`06-algorithm.md` §6.8, not §6.10 as the design text above says, and the same
SDS section gained a sentence on `segment.multiresolution`'s weights (§6.7).
Both figures are `Dimensionless` and have no `.um` variant. The finish step
computes them whether or not `Area`, `Perimeter` or `BoundingBox` are selected,
and records 0 for a zero area or an empty box. `segment.tissue_detect`,
`segment.contours` and `segment.label_image` build a fixed Area and Perimeter
plan and take no `measurements` parameter, so `Shape` is not reachable there;
giving them one is a follow-up for the owner to decide. Nothing else deviated.

