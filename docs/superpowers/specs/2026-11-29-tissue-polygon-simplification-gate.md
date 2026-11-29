# Tissue outline simplification gate: checkpoint report

Date: 2026-11-29. Branch `feat/tissue-simplify`. Spec:
`2026-11-29-tissue-polygon-simplification-design.md`, "Measured on ..." and
"Performance and memory". Written for the owner's sign-off.

## Verdict

On the owner's single-level brightfield test slide (traced at level 0),
`segment.tissue_detect` with `simplifyTolerancePx` 1 and `minimumHoleAreaPx` 256 cut
the stored outline from 557,780 vertices to 53,132 (about 10.5x), and the largest
region from 524,240 vertices to 49,614. Every simplified outline is valid, every
object in the simplified run is also in the default run with an unchanged
anchor, and the objects are identical at tile sizes 256 and 1024. The
simplification cost 0.89 s of wall time over a 4.17 s default run at tile 256
(0.27 s over 2.70 s at tile 1024). At tolerance 8 the outline is smaller still
(16,329 vertices); at tolerance 64 it is not smaller but larger (156,720
vertices) and costs more, see "Tolerances 8 and 64". One run on one slide: this
is evidence, not a proof.

## Measured figures

Test: `TissueSimplifyReal.SlideFromEnvironment`, Release, 4 workers, analysis
level 0. All figures are from one run of the test, made after the hole bound was
applied to the area before simplification (the figures of the first gate run,
61 objects and 53,145 vertices at tolerance 1, predate that change).

| Run | Tile | Objects | Total vertices | Largest region (vertices, holes) | Wall time |
|---|---|---|---|---|---|
| Default | 256 | 1,978 | 557,780 | 524,240, 10,513 holes | 4.17 s |
| Default | 1024 | 1,978 | 557,780 | 524,240, 10,513 holes | 2.70 s |
| Tolerance 1, hole bound 256 | 256 | 60 | 53,132 | 49,614, 1,169 holes | 5.06 s |
| Tolerance 1, hole bound 256 | 1024 | 60 | 53,132 | 49,614, 1,169 holes | 2.97 s |

The default figures match the spec's earlier measurement on this slide (557,780
vertices in total; largest region 524,240 with 10,513 holes), so the traced
outline the operation produces is the one the design was sized on. The object
count falls from 1,978 to 60 because the hole bound (256) is also the minimum
region area, applied to the area before simplification: every object under 256
px^2 is discarded, both islands inside removed holes (the documented side
effect) and standalone specks. The split between the two was not measured.

## Tolerances 8 and 64

The same test with `SLIDEIO_TISSUE_REAL_TOLERANCES=8,64`: hole bound 256, tile
256, 4 workers, one run each, in the same run as the table above (default
4.17 s).

| Tolerance | Objects | Total vertices | Largest region (vertices, holes) | Wall time | Over default | `simplifyPolygon` alone, largest default polygon, holes kept |
|---|---|---|---|---|---|---|
| 1 | 60 | 53,132 | 49,614, 1,169 holes | 5.06 s | 0.89 s | 0.57 s, 524,240 to 116,945 vertices |
| 8 | 60 | 16,329 | 15,783, 1,169 holes | 4.92 s | 0.75 s | 0.76 s, 524,240 to 265,182 vertices |
| 64 | 60 | 156,720 | 146,797, 1,169 holes | 5.61 s | 1.45 s | 5.91 s, 524,240 to 452,682 vertices |

Tolerance 64 is the surprise: the stored outline has about ten times the
vertices of tolerance 8, and the simplifier alone is ten times slower on the
largest polygon. The topology refinement splits shortcuts that would cross or
sweep over kept vertices, and on this polygon, with thousands of holes and
contacts, the larger the tolerance the more shortcuts fail it. The alone figures
keep all holes, so they bound the run's per-polygon cost from above; the run's
polygons have had their holes below the bound removed first. Every outline of
the tolerance 8 and 64 runs passed the validity check. Whether the vertex count
should be monotone in the tolerance is a question for the owner; nothing here
changes the guarantees (valid, anchor kept, error bound), which hold at both.

## Cost of the finish step

Method: wall time of the whole run, simplified minus default, at the same tile
size and worker count (one run each, so the difference carries run-to-run noise).
The simplifier was also timed alone, as `detail::simplifyPolygon` at tolerance 1
on the largest default-run polygon with its holes kept.

| Measure | Value |
|---|---|
| Simplified minus default, tile 256 | 0.89 s (default 4.17 s) |
| Simplified minus default, tile 1024 | 0.27 s (default 2.70 s) |
| `simplifyPolygon` alone, largest polygon, holes kept | 0.57 s, 524,240 to 116,945 vertices |

An earlier run of the same test gave 3.66 s default and 4.42 s simplified (0.76
s difference) at tile 256, with 2.45 s and 2.56 s at tile 1024 (0.11 s), and the
same vertex and object counts; `simplifyPolygon` alone took 0.54 s. The finish
step at tolerance 1 is well under the tissue stage's own time (about 21 percent
at tile 256, 10 percent at tile 1024 in the run above). The alone figure keeps
all holes, so it is an upper bound for the polygon the run simplifies after the
hole bound.

## Checks that passed

- Every simplified object passes the brute-force validity check
  (`polygonIsValid`).
- All 60 simplified objects are also in the default run, with the anchor
  unchanged.
- Simplified objects (ids, rings point for point, measurement count) are
  identical at tile 256 and 1024; so are the default objects.

## Not measured

The restriction-mask benchmark was not re-measured with the simplified store;
it is only needed if the owner wants it. The slide was run at tolerances 1, 8 and 64, with one
hole bound; other slides and settings are not covered. The
timings come from one run each.

## Sources

Test `tests/algorithm/test_tissue_simplify_real.cpp`, gated by
`SLIDEIO_TISSUE_REAL_SLIDE` (driver `SLIDEIO_TISSUE_REAL_SLIDE_DRIVER`, default
GDAL; extra tolerances from `SLIDEIO_TISSUE_REAL_TOLERANCES`); skipped when unset. The slide's path is not recorded in the repository.
