# Tissue outline simplification gate: checkpoint report

Date: 2026-11-29. Branch `feat/tissue-simplify`. Spec:
`2026-11-29-tissue-polygon-simplification-design.md`, "Measured on ..." and
"Performance and memory". Written for the owner's sign-off.

## Verdict

On the owner's single-level brightfield test slide (traced at
level 0), `segment.tissue_detect` with `simplifyTolerancePx` 1 and
`minimumHoleAreaPx` 256 cut the stored outline from 557,780 vertices to 53,145
(about 10.5x), and the largest region from 524,240 vertices to 49,614. Every
simplified outline is valid, every object in the simplified run is also in the
default run with an unchanged anchor, and the objects are identical at tile sizes
256 and 1024. The simplification cost 0.58 s of wall time over a 3.73 s default
run at tile 256 (0.20 s over 2.48 s at tile 1024). One run on one slide: this is
evidence, not a proof.

## Measured figures

Test: `TissueSimplifyReal.SlideFromEnvironment`, Release, 4 workers,
analysis level 0. All figures are from one run of the test.

| Run | Tile | Objects | Total vertices | Largest region (vertices, holes) | Wall time |
|---|---|---|---|---|---|
| Default | 256 | 1,978 | 557,780 | 524,240, 10,513 holes | 3.73 s |
| Default | 1024 | 1,978 | 557,780 | 524,240, 10,513 holes | 2.48 s |
| Tolerance 1, hole bound 256 | 256 | 61 | 53,145 | 49,614, 1,169 holes | 4.31 s |
| Tolerance 1, hole bound 256 | 1024 | 61 | 53,145 | 49,614, 1,169 holes | 2.68 s |

The default figures match the spec's earlier measurement on this slide (557,780
vertices in total; largest region 524,240 with 10,513 holes), so the traced
outline the operation produces is the one the design was sized on. The object
count falls from 1,978 to 61 because the discard bound is the larger of the region bound (0) and the hole bound (256), so every object under 256 px^2 is discarded: both islands inside removed holes (the documented side effect) and standalone specks. The split between the two was not measured.

## Cost of the finish step

Method: wall time of the whole run, simplified minus default, at the same tile
size and worker count (one run each, so the difference carries run-to-run noise).
The simplifier was also timed alone, as `detail::simplifyPolygon` at tolerance 1
on the largest default-run polygon with its holes kept.

| Measure | Value |
|---|---|
| Simplified minus default, tile 256 | 0.58 s (default 3.73 s) |
| Simplified minus default, tile 1024 | 0.20 s (default 2.48 s) |
| `simplifyPolygon` alone, largest polygon, holes kept | 0.49 s, 524,240 to 116,945 vertices |

A repeat run gave 3.57 s default, 4.44 s simplified (0.87 s difference) at tile 256 and 2.50 s vs 2.65 s at tile 1024, with the same vertex and object counts; `simplifyPolygon` alone took 0.43 s. The finish step is well under the tissue stage's own time (about 16 percent at
tile 256, 8 percent at tile 1024). The alone figure keeps all holes, so it is
an upper bound for the polygon the run simplifies after the hole bound.

## Checks that passed

- Every simplified object passes the brute-force validity check
  (`polygonIsValid`).
- All 61 simplified objects are also in the default run, with the anchor
  unchanged.
- Simplified objects (ids, rings point for point, measurement count) are
  identical at tile 256 and 1024; so are the default objects.

## Not measured

The restriction-mask benchmark was not re-measured with the simplified store;
it is only needed if the owner wants it. The slide was run once, at one
tolerance and one hole bound; other slides and settings are not covered. The
timings come from one run each.

## Sources

Test `tests/algorithm/test_tissue_simplify_real.cpp`, gated by
`SLIDEIO_TISSUE_REAL_SLIDE` (driver `SLIDEIO_TISSUE_REAL_SLIDE_DRIVER`, default
GDAL); skipped when unset. The slide's path is not recorded in the repository.
