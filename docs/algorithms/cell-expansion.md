# Cell expansion (`segment.expand_cells`)

This document describes the cell expansion algorithm of slideio-processor:
what it computes, how it decides which pixel belongs to which cell, and why the
result does not depend on how the slide is tiled.

| | |
|---|---|
| Operation name | `segment.expand_cells` |
| Implementation | [src/algorithm/segment/expand_cells.cpp](../../src/algorithm/segment/expand_cells.cpp) |
| Labelled distance | [src/algorithm/detail/labelled_distance.hpp](../../src/algorithm/detail/labelled_distance.hpp) |
| Public API | `ExpandCellsParameters`, `makeExpandCells()` in [include/slideio/processor/algorithm/segment/segment.hpp](../../include/slideio/processor/algorithm/segment/segment.hpp) |
| Requirements | UR-SEG-12, UR-SEG-17 |

## 1. Purpose

Nucleus detection finds nuclei, but a stain read from a nucleus alone misses
the cytoplasm around it: a membrane or cytoplasmic marker is read outside the
nucleus. Cell expansion approximates each cell by growing its nucleus by a
radius. Its output is a layer of **cells**: polygons in level-0 pixel
coordinates, one per nucleus, each with measurements of the whole cell and of
its compartments: the nucleus, the cytoplasm and, when a width is given, the
membrane.

A cell is not a segmentation of the cell body. It is the set of pixels within
`radiusPx` of its nucleus that no other nucleus is nearer to, stopped by an
optional **limit** raster (for example the tissue regions) and by nuclei too
large to be nuclei.

## 2. Overview

The nuclei come from an earlier stage, as a raster in which each pixel holds the
packed level-0 anchor of the nucleus covering it, or -1. The operation runs on
tiles of one pyramid level, the *analysis level*, each read with a margin (the
*halo*) so that every tile decides every competition for its pixels with the same
nuclei in view.

```mermaid
flowchart TD
    IN["Nuclei raster over tile + halo<br/>(Int64 anchors, -1 = none)<br/>+ input planes + optional limit raster"] --> BOX["Bounding box of each nucleus<br/>within the halo rect"]
    BOX --> SZ{"box wider or higher than<br/>maximumNucleusSizePx?"}
    SZ -- yes --> OVR["Oversize: grows nothing,<br/>its pixels are blocked,<br/>counted by the tile holding its anchor"]
    SZ -- no --> SEED["Seed: its pixels"]
    LIM["Limit raster<br/>0 or NaN: blocked"] --> GROW
    OVR --> GROW
    SEED --> GROW["Labelled distance transform<br/>nearest seed pixel within radiusPx,<br/>ties: smaller column, then row"]
    GROW --> CC["4-connected pieces of one label"]
    CC --> OWN["Keep the piece holding the nucleus's<br/>anchor pixel, if the tile's rect holds it"]
    OWN --> TRC["Trace outline, map to level 0"]
    TRC --> MEAS["Measure: standard kinds<br/>+ nucleus, cytoplasm and cell,<br/>+ membrane with a width"]
    MEAS --> EMIT["Emit whole, tagged with the nucleus's anchor<br/>(parent edge nucleus → cell)"]
    EMIT --> LAYER[("Target layer:<br/>cells")]
```

## 3. Inputs, outputs and parameters

### 3.1 Inputs

- **Nuclei:** one `Int64` plane bound under `nuclei`: the `ObjectAnchor` raster
  of the nucleus layer. Pixels beyond the level hold no nucleus.
- **Planes:** one to three planes of one type (`Byte`, `UInt16`, `Float32`,
  every type of the catalog). They are what the stage's chain prepared and what
  the compartment means are taken over.
- **Limit** (optional): a raster bound under `limit`; only its first plane is
  read.

### 3.2 Outputs

- One `Int32` output plane per tile: for each tile pixel of an emitted cell, the
  cell's 1-based index among the cells its tile emits, in the order their first
  pixel in the halo rect is met row by row; 0 elsewhere.
- Objects written to the target layer: one cell per nucleus that is not
  oversize, with the standard measurements of the selection and the compartment
  measurements of §7. Each is tagged with its nucleus's anchor.

### 3.3 Parameters

| Key | Type | Default | Range / rule |
|---|---|---|---|
| `nuclei` | string | required | not empty: the binding of the nucleus layer's anchor raster |
| `radiusPx` | int | required | 1 to 4096, in analysis-level pixels |
| `maximumNucleusSizePx` | int | required | 1 to 4096, in analysis-level pixels |
| `limit` | string | `""` (none) | not `nuclei` |
| `growth` | string | `"Distance"` | `"Distance"` or `"Propagation"` |
| `intensityWeight` | double | absent (0 with `"Propagation"`) | finite, at least 0; refused with `"Distance"` |
| `intensityCeiling` | double | absent (no ceiling) | finite; refused with `"Distance"` |
| `membraneWidthPx` | int | absent (no membrane) | 1 to 32, in analysis-level pixels |
| `membranePlane` | int | absent (plane 0) | 0 to 2, a plane of the input; refused without `membraneWidthPx`, 0 included |
| `membraneThreshold` | double | absent (no completeness) | finite, in the units of that plane; refused without `membraneWidthPx` |
| `containsEdges` | bool | true | assert a parent edge from each nucleus to its cell |
| `measurements` | string | standard selection | as `segment.connected_components` |
| `targetLayer` | string | the run's only bound layer | name of a bound layer |

Both sizes and the membrane width are in pixels of the analysis level, like every
size of the library; a caller converts from micrometres with the scene's pixel size and the level
scale.

This document describes growth by distance, the default. With `growth`
`"Propagation"` a pixel goes to the nucleus with the cheapest path over plane 0
instead; that rule, its ties, the weight, the ceiling and when to prefer which mode
are in [cell-propagation.md](cell-propagation.md).

Shared by both modes: the inputs, outputs and parameters (§3), the one-piece rule
of §4, the oversize rule (§6), the measurements (§7), the halo (§8), ownership (§9)
and the declared working set (§10). The definition of a cell in §1, the growth step
of §2, the nearest-seed rule and blocked-pixel list of §4, §5, §8's remark on ties
and the growth figures of §10 describe Distance; Propagation's are in
[cell-propagation.md](cell-propagation.md).

## 4. Growth: the nearest seed within the radius

For each pixel of the halo rect that is not blocked, the cell it belongs to is
the cell of the **nearest seed pixel** by Euclidean distance between pixel
centres, when that distance is at most `radiusPx`. A **seed pixel** is a pixel
of a nucleus that is not oversize. The distance is exact: it is the
two-pass lower-envelope distance transform of `pixel.distance_transform`
(Felzenszwalb and Huttenlocher), carrying with each output pixel the label of
the seed pixel that realised the minimum. Distances are compared as squared
integers, so there is no rounding.

**Blocked pixels.** No pixel is ever claimed that is

- outside the level;
- inside an oversize nucleus (§6);
- outside the limit: a pixel whose first plane in the limit raster is 0 **or
  NaN** (both block alike).

A nucleus's own pixels are its cell's whatever the limit says. A nucleus outside
the limit therefore keeps its own pixels as its cell, with cytoplasm area 0 and
fraction 1, and no cell is empty.

**One piece per cell.** The pixels assigned to one nucleus can fall apart where
the limit cuts them. The cell is the 4-connected set that holds the nucleus's
anchor pixel; other pieces are dropped. The anchor pixel is the level pixel
holding the level-0 anchor by the exact inverse of the level-to-level-0 mapping:
per coordinate, the largest level ordinate whose `llround(v · scale)` is at or
below the anchor's. It is the pixel the run's tile filter and its mask judge the
anchor by, and, for an anchor stored as this library's segmenters store it (the
level-0 corner of the nucleus's first pixel), that first pixel itself at any
level scale of at least 1. Dividing by the scale and rounding down would not be: where
`llround` rounds down it lands one pixel before the nucleus, losing the cell
when that pixel is a touching neighbour's or lies across a tile seam.
Nuclei are assumed connected, as this library's segmenters emit them. A nucleus
whose anchor pixel the growth gave to another nucleus or to none is skipped
silently; with anchors stored as above that happens only to a raster whose
anchors are not its objects' first-pixel corners. Pieces sharing one anchor are
judged on one bounding box across them all.

## 5. The tie rule

A pixel equidistant from two seed pixels goes to the seed pixel with the
**smaller column**, then the **smaller row**. That is what the envelope walk
gives, it depends on nothing but the positions of the seed pixels, and it is
therefore as independent of the tiling as an anchor-based rule would be: two
tiles that see both seed pixels break the tie the same way. The bisector
between two close nuclei is thus a staircase decided by the pixel grid alone.

## 6. The oversize rule

A nucleus whose bounding box, within the halo rect, is wider or higher than
`maximumNucleusSizePx` is **oversize**. It is not a seed, so it grows no cell.
Its pixels are blocked, so no neighbour's cell grows into it: a clump the nucleus
detector failed to split does not get a cell eaten out of it. It is counted
(`OperationContext::countOversizeObjects()`) by the tile that would keep an
object anchored at its anchor (`OperationContext::admitsAnchor()`: the tile
holds the anchor, the region of interest holds it exactly, and the tile's mask
admits its pixel), so the count is the same at every tile size, and a nucleus
is counted exactly where a cell anchored at it would be kept.

The size is a declaration, as in the object refinement: a nucleus larger than
it cannot be seen whole by every tile whose cells it can influence, so it is
taken out of the competition altogether rather than judged approximately.

A cell is at most `maximumNucleusSizePx + 2 * radiusPx` across.

## 7. Measurements

Every cell carries the measurements its `measurements` selection names, as
`segment.connected_components` defines them. Its compartments' areas, fraction and
means are set **whatever the selection**; their integrated intensities only when
the selection names `IntensityIntegrated`, which the standard one does not. The
nucleus is the cell's pixels that the nuclei raster gives its nucleus's anchor. With
`membraneWidthPx` the **membrane** is the band of §7.1 inside the cell's boundary.
The cytoplasm is the rest of the cell. No pixel is in two compartments. Without a
width there is no `membrane.*` measurement, and the cytoplasm is everything outside
the nucleus.

| Name | Unit | Meaning |
|---|---|---|
| `nucleus.area` | `SquarePixels` | pixel count of the nucleus times the level scale squared (level-0 pixels) |
| `cytoplasm.area` | `SquarePixels` | the same for the cytoplasm |
| `membrane.area` | `SquarePixels` | with `membraneWidthPx` only: the same for the membrane |
| `nucleus.fraction` | `Dimensionless` | nucleus over the cell's pixels, both as pixel counts |
| `nucleus.plane.<i>.mean` | `Intensity` | mean of input plane `i` over the nucleus |
| `cytoplasm.plane.<i>.mean` | `Intensity` | mean of input plane `i` over the cytoplasm |
| `membrane.plane.<i>.mean` | `Intensity` | with `membraneWidthPx` only: mean of input plane `i` over the membrane |
| `cell.plane.<i>.mean` | `Intensity` | mean of input plane `i` over the whole cell |
| `nucleus.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` only: sum of input plane `i` over the nucleus times the level scale squared |
| `cytoplasm.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` only: the same over the cytoplasm |
| `membrane.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` and `membraneWidthPx` only: the same over the membrane |
| `cell.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` only: the same over the whole cell |
| `membrane.completeness` | `Dimensionless` | with `membraneThreshold` only: the stained share of the membrane's sectors, 0 to 1 (§7.1) |

`area` stays the cell's polygon area. `<i>` is the plane's index in the chain's
input (not the scene channel), so a caller who orders a deconvolution's planes
knows which is the marker.

- **The fraction is a ratio of pixel counts**, not `nucleus.area / area`. At a
  non-integer level scale the polygon's level-0 vertices are rounded, its `area`
  differs from the compartments' pixel sum by O(perimeter), and the ratio could
  exceed 1. The ratio of counts is exact at any scale and at most 1.
- **Plane means** are summed in double in row-major order over the halo rect.
  NaN samples are skipped; infinite samples count. The cell's mean is
  its nucleus's sum plus that of its other pixels, over the samples of both.
- **A membrane width moves only the cytoplasm's numbers.** Every `nucleus.*` and
  `cell.*` measurement is the same to the bit with and without one, and so is
  `nucleus.fraction`.
- **A mean is absent, not zero,** when its compartment has no sample that is not
  NaN. With `cytoplasm.area` 0 no `cytoplasm.*` mean is set, and a plane that is
  NaN on every nucleus pixel sets no `nucleus.plane.<i>.mean`. The membrane follows
  the same rule. An integrated
  intensity is taken over the same samples and is absent in the same cases.
- The measurement kind `PlaneMean` has **no effect on cells**: the compartment
  means are emitted under every selection.

### 7.1 The membrane band and completeness

A membrane marker is read at the cell's edge. With `membraneWidthPx` *W* the
operation measures a band there. It does not look for the real membrane: the band
lies inside the boundary that growth produced, wherever that is.

**The band.** A pixel of the cell outside its nucleus is membrane when some pixel
that is not the cell's lies within *W* + ½ of it, between pixel centres:

```
dx² + dy² ≤ (W + ½)²

      outside │ cell
    ○    ○    │ ●    ●    ●    ·    ·        W = 3
              │ 1    2    3    4    5        pixels from the nearest
              │                              outside centre
              └─ the cell's edge, ½ a pixel beyond its outermost centres
    ● membrane      · cytoplasm
```

So a pixel is in the band when its centre lies within *W* of the edge. At *W* = 1
the band is the cell's outline: the pixels with an outside pixel among their 8
neighbours, a 4-connected curve. The nucleus's pixels are never membrane. Where the
nucleus reaches the boundary, the boundary is nucleus. A band wider than the
cytoplasm leaves `cytoplasm.area` 0.

**Every outside pixel counts,** whatever made it one: a neighbouring cell, the
radius, the limit, the level's edge, a hole inside the cell, or a piece the
one-piece rule (§4) dropped. A cell that the limit cuts therefore has membrane along
the cut and is judged there. Two touching cells each have a band along their shared
border. The band of a touching cell can still be smaller than a lone cell's, because
the touching cell is itself smaller.

**Completeness.** With `membraneThreshold` *T* the operation also measures how much
of the ring is stained, on input plane `membranePlane`:

1. The centre is the centroid of the nucleus's pixels.
2. The band's pixels fall into 36 equal sectors of 10° around that centre.
3. A sector **holds** when the plane has at least one sample there that is not NaN.
4. A holding sector is **stained** when the mean of those samples is at or above *T*.
5. `membrane.completeness` is the number of stained sectors over the number of
   holding ones.

Sectors that hold nothing drop out of the division. They are those where the nucleus
itself reaches the boundary, those whose samples are all NaN, and, in a small cell,
those that no band pixel's centre falls into.

`membrane.completeness` is **absent**

- without `membraneThreshold`;
- when no sector holds: the cell has no membrane pixel, or the plane is NaN on all of
  them;
- when the cell has no pixel of its nucleus, so no centre. That takes a raster whose
  anchors are not its objects' first pixels, where a cell's anchor pixel need not be a
  nucleus pixel. This library's segmenters do not write such rasters.

**Choosing *W* and *T*.** Set *W* at the membrane's thickness in analysis-level
pixels. A wider band takes in cytoplasm and dilutes the sector means: a 1-pixel stain
of value *v* on an unstained cell averages about *v* / 3 in a 3-pixel band. To find
*T*, run once with a width and no threshold. Read `membrane.plane.<i>.mean` of cells
you judge negative and of cells you judge positive, and set *T* between the two. Do
not set it at the positive value: a ring whose sector means sit at *T* scores about
one half.

**Cost.** The band test reads up to O(*W*²) neighbours for each cell pixel outside
the nucleus.

## 8. Exactness under tiling

The result must be the same whatever the tile size
(identical cells, measurements and parent edges are tested at tile sizes 64, 100
and 257 against a whole-image reference, and through a workspace at 100 and
256). The halo is what makes it so.

```
 ┌───────────────────────────────────────────────────────┐  halo'd context
 │  halo = 2·S + 2·r + W                                 │
 │   ┌───────────────────────────────────────────────┐   │
 │   │  competitors' pixels: within S − 1 + 2r + W   │   │
 │   │   ┌───────────────────────────────────────┐   │   │
 │   │   │  the cell's pixels: within S − 1 + r  │   │   │
 │   │   │   ┌───────────────────────────────┐   │   │   │
 │   │   │   │  TILE (holds the anchor pixel │   │   │   │
 │   │   │   │  of the nucleus it owns)      │   │   │   │
 │   │   │   └───────────────────────────────┘   │   │   │
 │   │   └───────────────────────────────────────┘   │   │
 │   └───────────────────────────────────────────────┘   │
 └───────────────────────────────────────────────────────┘
```

with `S` = `maximumNucleusSizePx`, `r` = `radiusPx` and `W` = `membraneWidthPx`, 0
when unset.

- A cell is owned by the tile whose rect holds its nucleus's anchor pixel. The
  nucleus is at most `S` across, so every pixel of the cell is within
  `S − 1 + r` of that rect.
- The membrane band (§7.1) is judged by pixels up to `W` beyond the cell's, so within
  `S − 1 + r + W`. Whether such a pixel is the cell's or a neighbour's must be decided
  as exactly as for the cell's own pixels. That is why the halo grows by `W`. This
  part is argued, not pinned by a test of its own.
- Every nucleus competing for any of these pixels has a pixel within `r` of it, so
  within `S − 1 + 2r + W` of the rect.
- A competitor is judged on its bounding box within the halo rect. If it leaves
  the halo, the part inside shows a side of at least `S + 1`, so every tile
  judges it **oversize** alike; if it does not leave the halo, it is judged on
  its whole box. Either way the verdict is the one every tiling reaches.

That argument needs the halo to hold the competitor's box up to the point where
the verdict is certain, which is why the halo is **`2·S + 2·r + W`**, twice the size
and not once. With only `S + 2·r + W` an oversize competitor cut by the halo edge
could show a box within the size cap and look eligible in one tiling, while in
another tiling it is seen whole and is oversize; the pixels it claimed would
differ. With twice the size in the halo, any nucleus that can influence a tile's
pixels is seen whole in that tile's halo, or shows a side over the cap there, so
it is judged the same at every tile size. This is pinned by the test
`ExpandCells.OversizeCompetitorCutByTheHaloIsJudgedTheSame`.

The tie rule (§5) depends on seed positions only, and the limit raster is read
over the same halo rect, so neither adds a dependence on the tiling. The centroid and
the sectors of §7.1 are computed from offsets to the nucleus's anchor pixel, so their
arithmetic is the same in every tile.

## 9. Ownership, parent edges and restriction

Each cell is emitted whole, never as a seam fragment, by the tile whose rect
holds its nucleus's anchor pixel, and is **tagged** with that anchor.

- **Parent edge.** With `containsEdges` (the default) the operation declares
  `EmitEdge::Contains`: at the end of the run the pipeline asserts the nucleus a
  child of its cell, one edge per cell. Storage accepts the edge only between two
  semantic layers where the cell layer is a proper ancestor of the nucleus layer,
  so a caller declares the cell layer above the nucleus layer, and the stage
  runner refuses a stage that does not before anything is written. With
  `containsEdges` false the operation declares `EmitEdge::NoEdge`: no edge is
  asserted, and the cell layer need not be an ancestor of the nucleus layer.
- **Admission at the tag.** The operation always names its `nuclei` binding as
  its provenance binding. Because its edge is not a derived-from edge, the run
  admits each tagged object by its tag's anchor rather than its own: the tile
  that owns a cell, the region of interest, the polygon and the stage's
  restriction all judge the **nucleus's** anchor. A restriction therefore admits
  a cell exactly when it admits its nucleus. The decision is this operation's
  own: another producer in the same run keeps judging its objects by their own
  anchors. It holds for objects handed to the seam merger too, though this
  operation emits none.

## 10. Memory and complexity

| Item | Value |
|---|---|
| Halo | `2 · maximumNucleusSizePx + 2 · radiusPx + membraneWidthPx` pixels on each side, the width 0 when unset |
| Working set per halo'd pixel | 509 bytes declared (measured ≤ 456.3 on adversarial inputs, MSVC) |
| Working set per tile | 16 KiB; with a membrane width *W*, 8 · (2*W* + 1)² bytes more |
| Growth | `O(n)` in halo'd pixels, independent of the radius |
| Labelling and tracing | nearly linear in halo'd pixels and ring vertices |
| Membrane band, with a width *W* | `O(W²)` per cell pixel |

The 509 bytes per halo'd pixel are, in bytes: the nuclei's bounding boxes in a
hash map (96), the tracing and emission as `segment.watershed` declares them
(288), per region its chosen flag, tag and cell index (13), and the two
compartments' sums per cell (2 × 56). The growth's own arrays (27 bytes per
pixel) are freed before tracing and are not in the peak. A membrane width adds
nothing per pixel, since the sums and sectors of the band are kept for one cell at a
time. It adds the offsets of the band's disc, 33,800 bytes per tile at the widest,
and it widens the halo. The inputs measured with a membrane peaked at 116 bytes per
halo'd pixel.

**The declaration bounds tile concurrency and memory budgets.** It is paid per
halo'd pixel, and the halo is large. At radius 10 and size 120 with 256-pixel
tiles the halo'd side is 256 + 2 × (2 × 120 + 2 × 10) = 776 pixels, about 306 MB
declared per tile. The figure is dominated by numerous tiny cells (every pixel a
nucleus of its own is the measured worst case); long thin cells measure under 46
bytes per pixel. A caller with large nuclei or a large radius should expect the
run to admit fewer tiles at once, or should choose smaller tiles.

## 11. Choosing parameters

- **Radius.** A cell reaches at most `radiusPx` from its nucleus, so it is not a
  partition of the tissue: pixels farther than the radius from every nucleus
  belong to no cell. Pick it from the cell-to-nucleus size ratio of the tissue;
  remember it is in analysis-level pixels.
- **Maximum nucleus size.** Pick the largest plausible nucleus. A smaller value
  turns real nuclei into oversize ones, which get no cell and block their
  neighbours; a larger one widens the halo, and with it the declared memory per
  tile, quadratically.
- **Limit.** Bind the tissue layer's anchor raster, or any mask raster, to keep
  cells out of the glass. A nucleus partly outside the limit keeps its own
  pixels.
- **Membrane.** Set `membraneWidthPx` at the membrane's thickness, and
  `membraneThreshold` between the membrane means of negative and of positive cells,
  read from a run without a threshold (§7.1). Use `limit` with care: a cell it cuts
  is judged along the cut too.
- **Layers.** Declare the cell layer above the nucleus layer for parent edges.

## 12. Validation summary

| Check | When |
|---|---|
| `nuclei` not empty; `radiusPx` and `maximumNucleusSizePx` from 1 to 4096; `limit` differs from `nuclei` | when the operation is created, naming the key |
| `membraneWidthPx` from 1 to 32; `membranePlane` from 0 to 2; `membraneThreshold` finite; neither of the last two without `membraneWidthPx` | when the parameter is set or the operation is created, naming the key |
| Planes: one to three, and `membranePlane` one of them | `Pipeline::validate()` |
| `nuclei` bound to one `Int64` plane; a raster bound under `limit` when set | on the first tile of a run, before anything is emitted |
| Parent edges: the cell layer a proper ancestor of the nucleus layer, both semantic | the stage runner's gate, before anything is written |
| Identical objects, measurements and parent edges at tile sizes 64, 100 and 257 | `ExpandCells.TilingInvariantAtThreeSizes` |
| Every cell kept at level scale 1.25: nuclei on tile seams and beside a touching neighbour, at the whole level and tile sizes 257 and 65 | `ExpandCells.NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize` |
| At *W* = 1 the band is the cell's outline; at *W* = 3 it equals a brute-force band; the compartments' areas add up to the cell's | `ExpandCells.MembraneWidthOneIsTheOutline`, `ExpandCells.MembraneWidthThreeMatchesTheBruteForceBand` |
| A band along a shared border, a cut by the limit, the level's edge and a hole | `ExpandCells.TwoTouchingCellsHaveMembraneAlongTheirBorder`, `ExpandCells.MembraneRunsAlongALimitCutAndTheLevelEdge` |
| A band wider than the cytoplasm leaves none | `ExpandCells.MembraneWiderThanTheCellLeavesNoCytoplasm` |
| `nucleus.*` and `cell.*` the same to the bit with and without a width | `ExpandCells.NoWidthLeavesEveryNumberAsBefore` |
| Completeness about one half on a half-stained ring, 1 and 0 at the extremes, taken around the nucleus's centroid and on the chosen plane | `ExpandCells.CompletenessOfAHalfStainedRing`, `ExpandCells.CompletenessIsOneAndZeroAtTheExtremes`, `ExpandCells.CompletenessIsAroundTheNucleusCentroid`, `ExpandCells.CompletenessReadsTheChosenPlane` |
| Sectors the nucleus fills drop out; a cut by the limit is judged | `ExpandCells.SectorsTheNucleusFillsDropOut`, `ExpandCells.ACutByTheLimitIsJudged` |
| Completeness absent without a threshold, a sample or a nucleus pixel | `ExpandCells.CompletenessIsAbsentWithoutASampleOrAThreshold`, `ExpandCells.CompletenessIsAbsentWithoutANucleusPixel` |
| Membrane and completeness identical at tile sizes 64, 100 and 257 in both growth modes | `ExpandCells.MembraneTilingInvariantAtThreeSizes`, `ExpandCells.PropagationMembraneTilingInvariantAtThreeSizes` |
| The same at level scale 1.25, at the whole level and tile sizes 257 and 65 | `ExpandCells.MembraneNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize` |
| Membrane parameters and measurements through a workspace | `ExpandCellsStage.MembraneThroughAWorkspace` |
| Working set within its declaration on adversarial inputs, with and without a membrane | `WorkingSetSegment.ExpandCellsBoundedOnAdversarialInputs` |
| The disc offsets of a membrane width declared per tile | `WorkingSetSegment.ExpandCellsDeclaresTheDiscOffsets` |

## References

- Felzenszwalb, P. F. and Huttenlocher, D. P., "Distance transforms of sampled
  functions", *Theory of Computing* 8:415–428 (2012).
- SDS `06-algorithm.md` §6.7, `05-pipeline.md` §5.5, `04-workspace.md` §4.4.
- Designs: `docs/superpowers/specs/2026-12-11-cell-detection-design.md` and, for the
  membrane, `docs/superpowers/specs/2026-12-31-membrane-compartment-design.md`.
