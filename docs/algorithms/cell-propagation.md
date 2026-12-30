# Cell propagation (`segment.expand_cells`, `growth` `"Propagation"`)

This document describes how slideio-processor grows nuclei into cells along an
intensity plane, how to choose the weight and the ceiling, and when growth by
distance is the better choice. What the two modes share, from the oversize rule to the
measurements, is in [cell-expansion.md](cell-expansion.md).

| | |
|---|---|
| Operation name | `segment.expand_cells` |
| Implementation | [src/algorithm/segment/expand_cells.cpp](../../src/algorithm/segment/expand_cells.cpp) |
| Flood | [src/algorithm/detail/propagate_labels.hpp](../../src/algorithm/detail/propagate_labels.hpp) |
| Public API | `CellGrowth`, `ExpandCellsParameters`, `makeExpandCells()` in [include/slideio/processor/algorithm/segment/segment.hpp](../../include/slideio/processor/algorithm/segment/segment.hpp) |
| Requirements | UR-SEG-16 |

## 1. Purpose

Growth by distance gives a pixel to the nearest nucleus, whatever the cytoplasm
looks like. Cells of unequal size meet at the dim gap between them, not at the
bisector. Propagation gives a pixel to the nucleus with the cheapest path over a
cytoplasm image, where a step costs more across an intensity change. It is the
idea behind CellProfiler's "Propagation" method for secondary objects, with a
different cost (§5).

## 2. The cost

Plane 0 of the chain is the cytoplasm image *I*. Paths step between 8-neighbours.
A step of length Δd, 1 to the side or √2 diagonally, costs

    √(Δd² + (w · (I(q) − I(p)))²)

with w the `intensityWeight`, in pixels per unit of plane 0: an intensity change of
1 / w alone costs as much as one pixel step. Every pixel of a nucleus is a source
at cost 0, and a step out of a nucleus pixel costs Δd alone: the nucleus's own
intensity is not compared (§3). A pixel belongs to the nucleus with the least cost, when that cost is at
most `radiusPx`.

With an `intensityCeiling` *c* set, the cost takes min(I, c) in place of I: a sample
above the ceiling counts as the ceiling, so a change between two samples at or above
it costs nothing. Without one, every sample counts as it is. The ceiling enters the
cost only. Blocking is judged on the sample itself, and the measurements are taken
from the plane as it is.

- **Ties** go to the nucleus with the smaller packed level-0 anchor.
- **Blocked pixels** are never claimed and never stepped through: pixels beyond the
  level, pixels of an oversize nucleus, and pixels where `limit` is 0 or NaN. A
  path goes around them, while growth by distance measures straight across. A path
  can pass between blocked pixels that touch only at a corner, so a limit should be
  at least 4-connected where it must hold.
- **Samples that are not finite** block a pixel outside every nucleus, whatever the
  ceiling. A step from or to such a sample on a nucleus costs Δd.
- **A nucleus's own pixels** stay its cell's, whatever the limit or the plane says.

## 3. Choosing the weight

The weight decides the border between neighbouring nuclei. Crossing a dim line and
climbing out again costs about 2 · w · contrast, and the distance advantage this has
to outweigh is at most about `radiusPx` = *R*. The rule is

    w ≈ R / (2 · contrast)

with contrast the difference between the cytoplasm and the dim gap, in plane 0's
units. With a radius of 40 pixels and a contrast of 1 that is a weight of 20, the
setting of `ExpandCells.PropagationStopsAtADimGap`. Where a nucleus touches the gap,
the step into it is free of the intensity term and crossing costs only about
w · contrast; use up to twice the weight, R / contrast, there. That weight moves the
border with a neighbour across the gap. It does not stop a cell at bare glass: a
sharp-edged nucleus whose detected outline touches the glass takes its free step onto
it, and the glass is flat, so the cell grows into it at any weight. The bindings'
example measured 745 cytoplasm pixels, 227 of them on glass, at weights 117, 469 and
1000 alike, against 265 on glass by distance. A blurred edge is charged on the way
out: the same nucleus blurred by one pixel, with the ceiling, reached 7 pixels onto
the glass at 117 and 2 at 469. To end cells at the tissue, bind a tissue mask as
`limit`.

The contrast between nucleus and cytoplasm does not enter the rule, because the step
out of a nucleus costs only its length. A nucleus is where paths start, and its
stain within the outline is not part of the landscape they are judged on. If that step were charged, a
counterstained nucleus would pin its own cell. In the synthetic IHC slide of the
bindings' example, the blue nuclei have a hematoxylin optical density of 0.92 in
tissue at 0.051. At a radius of 12 pixels a charged first step would use up the whole
radius from a weight of 14 upward, while the rule asks for 12 / (2 · 0.051) ≈ 118, for
a gap of unstained glass at 0.

- **Stopping is the limit's job.** Crossing the cytoplasm's edge once adds only
  about w · contrast, and the rest of the radius is still available beyond it. Bind
  a cytoplasm or tissue mask as `limit` to end cells there.
- **A very large weight** makes any intensity change cost more than the radius, so
  where the plane varies a cell barely leaves its nucleus. It is not recommended.
- **Weight 0**, also what an absent weight means, leaves the path's length alone. Its
  cells are octagonal, an approximation of round ones, and go around a limit. It is
  not growth by distance.

### Choosing the ceiling

The free step out of a nucleus covers one pixel. A nucleus with a soft edge leaves
stain further out than that, outside its detected outline, and the fall-off to the
cytoplasm is charged like any other change. The bindings' example measured this on a
synthetic slide. A blue nucleus, 0.92 in tissue at 0.051, was blurred by one pixel. At
a radius of 12 pixels and a weight of 117, about what the rule gives, its cell had a
cytoplasm of 60 pixels, against 665 for a brown nucleus's. No weight both grew the cell
and stopped it at the gap.

`intensityCeiling` removes that charge. **Set it at the cytoplasm's typical value on
plane 0.** Stain denser than the cytoplasm then costs nothing beyond the path's length,
however soft its edge, and a gap paler than the cytoplasm costs what it did. To read
the value, run the stage once with `"Distance"` on the same planes and take a typical
`cytoplasm.plane.0.mean` over the cells, such as the median. That mean is over a whole
ring, so soft nuclear edges in it raise it and gaps in it lower it. It reads high
exactly where the ceiling is needed: in the bindings' example the ring of a soft
blue nucleus read 0.078 for a cytoplasm of 0.051, and that value as the ceiling left
the cell at 578 pixels at weight 117 and 371 at 234, against 706 and 661 with 0.051.
Prefer the reading of cells with little stain beyond the nucleus, in IHC the positive
cells, or the lower values; if raising the weight shrinks the cells, the ceiling is
too high.

- **Below the cytoplasm** the ceiling takes contrast from every gap. The contrast in
  the rule for the weight is then the ceiling minus the gap.
- **At the gap's value or below** no contrast is left, and the border returns to the
  midline between the nuclei, as at weight 0.
- **Above the cytoplasm** every gap keeps its contrast, but stain between the
  cytoplasm's value and the ceiling is charged again.
- **On a plane where more stain is a lower value**, such as brightness, the ceiling
  does harm: it clamps the pale side, and at the cytoplasm's value it removes the
  gap's contrast. Use an absorbance plane.

## 4. When to prefer distance

Growth by distance is the default, and the better choice when:

- no plane shows the cytoplasm, or it does not dim between neighbouring cells;
- a cell should be a ring of fixed width around its nucleus;
- running time matters: distance growth is O(n) in the pixels of the halo'd tile,
  propagation O(n log n).

`intensityWeight` and `intensityCeiling` are refused with `"Distance"`.

## 5. Exactness under tiling

A step never costs less than its length, so a path of cost at most *R* stays within
*R* of both its ends. Everything that decides a pixel therefore lies inside the halo
growth by distance already has, 2 · `maximumNucleusSizePx` + 2 · `radiusPx`. Equal
costs are settled by a global order, and every tile that holds two paths computes the
same sums for them. That the halo suffices is tested, not proven.

CellProfiler's propagation weighs the spatial distance against the intensity
difference with a regularisation factor λ (0: intensity only; large: distance only).
At small λ a step can cost less than its length, so the straight-line reach is not
bounded by the cap, which is why this library's cost keeps the step length as a floor.
CellProfiler's λ values therefore do not carry over to `intensityWeight`.

The declared working set is that of growth by distance, 509 bytes per halo'd pixel:
the flood takes 46 of them, before the tracing that sets the peak.

## 6. Validation summary

| Check | Test |
|---|---|
| The border follows a dim line off the bisector | `ExpandCells.PropagationStopsAtADimGap` |
| An octagon at weight 0, and with no weight | `ExpandCells.PropagationWeightZeroGrowsAnOctagon` |
| A dark nucleus grows the cell of a pale one at any weight | `ExpandCells.PropagationDarkNucleusGrowsLikeAPaleOne` |
| A step out of a nucleus costs its length | `PropagateLabels.SeedStepCostsItsLength` |
| With the ceiling at the cytoplasm's value a soft-edged dark nucleus grows the cell of a pale one | `ExpandCells.PropagationCeilingGrowsASoftDarkNucleusLikeAPaleOne` |
| A ceiling at the gap's value moves the border to the midline; one at or above the cytoplasm leaves it | `ExpandCells.PropagationCeilingAtTheGapMovesTheBorderToTheMidline` |
| An infinite sample blocks whatever the ceiling | `ExpandCells.PropagationCeilingWithInfiniteSampleBlocks` |
| A sample paler than the ceiling is charged as before | `PropagateLabels.CeilingLeavesPalenessCharged` |
| Behind a wall in the limit only through its gap | `ExpandCells.PropagationGoesAroundTheLimit` |
| NaN and infinite samples block outside a nucleus | `ExpandCells.PropagationNonFinitePlaneBlocks` |
| The flood equal to a brute-force reference, without and with a ceiling | `PropagateLabels.MatchesTheBruteForceReference`, `PropagateLabels.CeilingMatchesTheBruteForceReference` |
| Ties to the smaller anchor | `PropagateLabels.TiesGoToTheSmallerAnchor` |
| Identical cells and measurements at three tile sizes | `ExpandCells.PropagationTilingInvariantAtThreeSizes` |
| Working set within its declaration | `WorkingSetSegment.ExpandCellsBoundedOnAdversarialInputs` |

## 7. Follow-up

The mode reaches Python by name, through the parameter bag. The bindings' example
`ihc_scoring.py` offers it as `--cell-growth propagation` with `--cell-intensity-weight`
and `--cell-intensity-ceiling` (bindings main 768b76a); its manual's section 3.4 gives
the measured figures quoted here.

## References

- SDS `06-algorithm.md` §6.7.
- Design: `docs/superpowers/specs/2026-12-30-cell-propagation-design.md`, amended by
  `docs/superpowers/specs/2026-12-30-propagation-seed-step-design.md` and
  `docs/superpowers/specs/2026-12-30-propagation-intensity-ceiling-design.md`.
