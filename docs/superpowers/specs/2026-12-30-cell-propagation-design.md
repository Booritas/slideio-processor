# Propagation growth for `segment.expand_cells` (roadmap 1.4) — design

Date 2026-12-30. Library repo. Approved approach: a growth mode on the existing operation with a
cost never below the step length (option 1 of §3).

## 1. Intent

`segment.expand_cells` grows each nucleus into a cell by straight-line distance: a pixel within
`radiusPx` goes to the nearest nucleus, whatever the cytoplasm looks like. Real cells end where
the cytoplasm ends and where it dims between neighbours, and cells of unequal size meet at the
dim gap, not at the bisector. CellProfiler's default secondary-object method, "Propagation",
assigns each pixel to the nucleus with the cheapest path, where a step costs more across an
intensity change, bounded by a cytoplasm mask. Roadmap row 1.4 asks for that; the user chose the
propagation cost with a weight over the watershed-by-intensity flood.

## 2. Goals, non-goals, anti-goals

Goals.

- G1 `growth` = `Propagation` on `segment.expand_cells`: each pixel belongs to the nucleus with the
  cheapest path over plane 0, the cytoplasm image, with a weight `intensityWeight` setting how an
  intensity change costs against distance, stopped by `limit` and capped at `radiusPx`.
- G2 `growth` = `Distance` (default) is today's operation exactly: bag, halo, growth, every
  existing test unchanged.
- G3 The cell model is reused whole: one cell per nucleus, compartments and their means and
  integrals, the parent edge, admission at the nucleus's anchor, ownership, oversize handling,
  the output plane.
- G4 Exact at every tile size with the halo the operation has today, 2 · `maximumNucleusSizePx`
  + 2 · `radiusPx`, with the same tests the operation has (three tile sizes, non-integer scale,
  restriction) run in the new mode as well.
- G5 Reaches Python by name (the bag), no bindings code in this plan.

Non-goals.

- CellProfiler's λ parameterisation (its cost can fall below the step length; §3).
- A new operation; the watershed-by-intensity variant (available today through
  `segment.watershed` with the nuclei anchor raster as seeds, without the cell model).
- Changing the Distance growth (straight-line nearest seed through obstacles) to a geodesic one.
- Example or manual changes in the bindings (follow-up: `ihc_scoring.py` options).

Anti-goals.

- A result that depends on tile size by a single pixel; a halo change in either mode.
- A working-set declaration that the meter contradicts.

## 3. Approaches considered

1. **Growth mode on `segment.expand_cells`, step cost ≥ step length (chosen).** Two keys; the
   cell model, halo and invariance argument reused.
2. CellProfiler's own cost: compatible numbers. CellProfiler's propagation weighs the spatial
   distance against the intensity difference with a regularisation factor λ (0: intensity only;
   large: distance only). At small λ a step can cost less than its length, so the straight-line
   reach is not bounded by the cap, which is why this library's cost keeps the step length as a
   floor. With it the halo and the invariance argument would have to be redone.
3. A separate `segment.propagate_cells`: a parallel catalog entry, documentation and bindings path
   for one choice inside one step.

## 4. The rule, exactly

Definitions. I(p) is plane 0's sample at pixel p as a double. Steps join 8-neighbours; a step's
length Δd is 1 (side) or √2 (diagonal). w = `intensityWeight` ≥ 0. R = `radiusPx`.

**Step cost.** cost(p → q) = √(Δd² + (w · (I(q) − I(p)))²). It is never below Δd, so a path of
cost at most R has length at most R, and every pixel on it lies within straight-line distance R
of both ends. When I(p) or I(q) is not finite (NaN or infinite) the intensity term is 0 (the step costs Δd);
such pixels are blocked unless they belong to a nucleus (below). Amended: a step whose origin p is a
nucleus pixel costs Δd, with no intensity term (`2026-12-30-propagation-seed-step-design.md`).
Amended again: with the optional `intensityCeiling` c, the cost, and only the cost, takes min(I, c) for
I (`2026-12-30-propagation-intensity-ceiling-design.md`).

**Blocked pixels** (never claimed, never stepped through): pixels beyond the level; pixels of an
oversize nucleus; pixels whose first `limit` plane is 0 or NaN, when `limit` is bound; and, in
Propagation only, a non-nucleus pixel whose plane-0 sample is not finite (NaN or infinite). A nucleus's own pixels are its
cell's whatever the limit or the plane says, as today.

**Seeds and paths.** Every pixel of an eligible (not oversize) nucleus is a source at cost 0 for
that nucleus. A pixel's cost for a nucleus is the least sum of step costs over paths from one of
its pixels through unblocked pixels. The pixel belongs to the nucleus with the least cost when
that cost is at most R; ties between nuclei go to the smaller packed level-0 anchor (the raster's
value), a global order that no tile changes. A pixel no nucleus reaches within R belongs to none.
Nucleus pixels keep their nucleus (cost 0 to it).

**Everything after growth is unchanged:** 4-connected pieces, one piece per cell (the one holding
the anchor pixel; a piece joined only diagonally is dropped, as any cut-off piece is), tracing,
compartments and their means, emission by the owning tile, admission, oversize counting.

**Weight 0** is the eight-neighbour path distance, an octagonal approximation of the Euclidean
distance that also goes around a limit instead of across it; it does not reproduce `Distance`
mode pixel for pixel and is documented as such, not refused.

**What the weight decides (controller's call after the builder check).** The cost does not stop a
cell at the cytoplasm's edge: crossing an edge once adds only about w · contrast to a path, and the
remaining radius is still available beyond it. Stopping is the `limit` raster's job, as the
cytoplasm mask is in CellProfiler. The cost decides the competition between neighbouring nuclei:
a pixel beyond a dim line between two cells is reached by one nucleus without crossing the line
and by the other at the line's extra cost, so the border follows the line when that extra cost
outweighs the distance advantage. Crossing a dim line and climbing out again costs about
2 · w · contrast, and the distance advantage is at most about R, so the robust rule is
**w ≈ R / (2 · contrast)**, with contrast the difference between cytoplasm and the dim gap in the
plane's units; the header, catalog text and algorithm note say this and nothing stronger. A very
large weight makes any intensity change cost more than R, so on real data a cell barely leaves its
nucleus; the text says so and does not recommend it.

**Tile invariance.** A pixel P a tile owns lies within `maximumNucleusSizePx` − 1 + R of the tile
rect (ownership by the nucleus's anchor pixel, as today). Any nucleus that can claim P has a pixel
within R of P (the path's length bound), and every pixel of any path that decides P's cost or its
claimant lies within R of P. So everything that decides P lies within size − 1 + 2R of the tile
rect, inside the halo; the oversize judgement of a competitor cut by the halo is the argument the
operation already makes (a competitor that leaves the halo shows a side longer than size). The
least cost is a function of that data alone. Floating-point: two paths of mathematically equal
cost may compare either way, but both paths and both sums are computed identically by every tile
whose halo holds them, so the comparison is the same; and the tests, not a proof, decide that the
halo suffices, as for the watershed (SDS 06 "tested, not proven").

**Parameters.**
| Key | Type | Default | Range |
|---|---|---|---|
| `growth` | string | `Distance` | `Distance` or `Propagation`; recorded only as `Propagation` (an explicit `Distance` leaves the bag as today) |
| `intensityWeight` | double | absent (0 with Propagation) | finite, ≥ 0; recorded only when set; refused with `Distance` ("parameter 'intensityWeight' applies only to Propagation growth") |

Typed API: `enum class CellGrowth : int32_t { Distance, Propagation }`;
`ExpandCellsParameters::growth(CellGrowth)`, `intensityWeight(double)` (refuses negative or
non-finite: "ExpandCellsParameters: parameter 'intensityWeight' must be finite and not negative");
getters `CellGrowth growth() const`, `bool hasIntensityWeight() const` and `double intensityWeight()
const` (0 when unset; public headers may not use `<optional>`, the `public_headers_abi` test forbids it). By name: unknown spelling of `growth` refused naming the key. The descriptor text in the
catalog explains the cost and the weight's unit.

## 5. Implementation shape

- Growth step 4 of `expand_cells.cpp` branches on the mode after the seeds and blocked flags are
  built (they are shared). Propagation: a multi-source Dijkstra over the halo rect with a binary
  heap of (cost, anchor, pixel) entries, lazy deletion, settled flags; relaxation over the 8
  neighbours of an unblocked pixel; a pixel is settled once; an entry is pushed only when it
  improves the pixel's (cost, anchor) pair under the tie rule; costs above R are not pushed. Plane
  0 is read once into a double buffer (NaN kept). Output: `labels` as today (anchor or -1).
- Shared helper `detail::propagateLabels(...)` in `src/algorithm/detail/propagate_labels.hpp`
  with the same calling style as `labelledDistance` (seeds, blocked, plane, width/height, weight,
  maximum, labels out), so a brute-force reference in the tests can be written against the same
  contract (all shortest paths by a plain O(n²) relaxation, or Bellman-Ford style, on small inputs).
- Working set, per halo pixel, during growth (controller's call: an indexed binary heap with
  one entry per pixel and decrease-key, so nothing grows during the flood and no reallocation
  doubles a buffer): plane copy 8, heap entry 16 (pixel index and cost; the entry is the pixel's cost, no
  separate cost array), heap position 4, settled 1, plus the seeds 8, blocked 1 and labels 8
  as today: 46 (as built), freed before
  tracing but for the labels. Far below the 413 of tracing and emission, so the declared 509 per
  halo pixel stands; the `kBytesPerPixel` comment gains the Propagation line, and the meter test
  (`test_working_set_segment.cpp`) adds a Propagation input with sparse nuclei, a radius large
  enough that growth covers the tile, and a textured plane, so the relaxation is stressed (every
  pixel a nucleus would leave nothing to grow into).
- Complexity: O(n log n) in halo pixels; the descriptor says so.

## 6. Verification

`tests/algorithm/test_expand_cells.cpp`:
- `GrowthRoundTripsByNameAndTyped`, `IntensityWeightRefusedWithDistance`,
  `IntensityWeightRejected` (negative, NaN, inf), `GrowthSpellingRefused`.
- `PropagationWeightZeroIsTheOctagonalDistance`: two distant discs on a flat plane grow octagons
  of path radius R; equality with the brute-force reference.
- `PropagationStopsAtADimGap`: two discs of different sizes, plane bright on each cell's side
  and a dark 2-px line off the bisector; w = R / (2 · contrast): the boundary follows the line;
  w = 0: the bisector (octagonal).
- `PropagationGoesAroundTheLimit`: a wall in the limit with a gap; the cell reaches behind the
  wall only through the gap and only within the cap.
- `PropagationNonFinitePlaneBlocks` (NaN and infinity) and `PropagationNaNOnANucleusCostsTheStep`.
- `PropagationTiesGoToTheSmallerAnchor`.
- `PropagationMatchesTheBruteForceReference` on a few random small inputs (seeds, limit, plane).
- `PropagationTilingInvariantAtThreeSizes` (the seam layout on a textured plane, w > 0),
  `PropagationNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize`,
  `PropagationRestrictionAdmitsACellWhereItsNucleusIs`, `PropagationCompartmentsMatchHandSums`.
- The existing tests untouched (G2).
- As built, three of these are tests of the helper, in `tests/algorithm/test_propagate_labels.cpp`:
  `PropagationTiesGoToTheSmallerAnchor` is `PropagateLabels.TiesGoToTheSmallerAnchor`,
  `PropagationMatchesTheBruteForceReference` is `PropagateLabels.MatchesTheBruteForceReference` and
  `PropagationNaNOnANucleusCostsTheStep` is `PropagateLabels.NaNOnASeedCostsTheStep`.
`tests/workspace/test_expand_cells_stage.cpp`: one stage test in Propagation mode with a limit
from a tissue layer. `test_working_set_segment.cpp`: the Propagation input.

## 7. Documentation

Header (`segment.hpp`: table, enum, the operation's brief gains the Propagation paragraph); SDS 06
§6.2 keys, §6.7 subsection (growth step 2 gains the Propagation rule and the invariance
paragraph), §6.9/§6.10 rows, the working-set table's Propagation line; `requirements.md`: UR-SEG-16
(Should) "grow by propagation over an intensity plane" with acceptance = the dim-gap, limit and
tiling tests, "Changes in 0.32"; traceability rows; roadmap row 1.4 done; a short
`docs/algorithms/cell-propagation.md` (the cost, the weight's unit, when to prefer it, the octagonal
note). Bindings follow-up listed in the roadmap row: `ihc_scoring.py` `--cell-growth` and
`--cell-intensity-weight`.

## 8. Left to the builder

Whether the plane buffer is float or double (double, if
the exactness tests prefer it); the fixtures' exact geometry and plane values; the brute-force
reference's form; the enum's spellings' table in the catalog.
