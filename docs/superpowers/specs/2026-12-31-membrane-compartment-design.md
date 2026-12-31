# Membrane compartment and completeness for `segment.expand_cells` (roadmap 1.5)

Date 2026-12-31. Library only; extends `segment.expand_cells` (cell-expansion.md,
cell-propagation.md; main 6d0e0fa). The bindings and the IHC example follow separately.

## Intent

A membrane marker (HER2, PD-L1) is read at the cell's edge, and HER2's 2+ and 3+ scores
rest on whether the ring of stain is complete or partial. Today a cell has two compartments,
its nucleus and the cytoplasm, which is everything else; a membrane marker scores the whole
cytoplasm, so cytoplasmic and membranous staining cannot be told apart and completeness
cannot be measured at all. This design adds a third compartment, the **membrane**, a band of
a chosen width inside the cell's outer boundary, and a measurement, **membrane
completeness**, the fraction of the cell's boundary where the chosen plane is at or above a
threshold.

Goals: the membrane measured like the other compartments; completeness as one number per
cell that a rule can threshold; the default run byte-identical; exact under tiling.

Non-goals: finding the real membrane as a stain ridge (the cell-detection design ruled it
out; the band sits at the cell boundary that growth produced, whatever that boundary is);
completeness per plane (one plane, chosen); the bindings, the example and the viewer; a
membrane on objects of other operations (`measure.intensity` is unchanged).

Anti-goals: changing any existing number when no membrane width is given; a halo that
depends on the data; per-cell memory that grows with the sector count.

## Approaches considered

**Where the membrane lies, and what the cytoplasm then is.**

1. **Partition (chosen, the user's decision).** With a width set, the cell is nucleus, membrane
   and cytoplasm, disjoint: the cytoplasm shrinks to the interior between nucleus and band,
   so cytoplasmic and membranous staining are read apart, as HER2 needs. Without a width,
   nothing changes.
2. Overlay: the membrane as a band over the cytoplasm, every cytoplasm number unchanged.
   Rejected: a cytoplasm that includes the membrane cannot tell the two patterns apart.
3. A band straddling the boundary. Rejected: pixels outside the cell belong to neighbours;
   it needs more halo and breaks the partition.
4. A polygon inset. Rejected: the polygon is a tracing of the raster the measurements read;
   the two would disagree by rounding.

**Completeness.**

1. **Angular sectors (chosen).** The band is split into 36 sectors of 10° around the
   centroid of the nucleus. A sector is stained when the mean of the chosen plane over its
   band pixels is at or above the threshold; completeness is the stained sectors over the
   sectors that hold a band pixel with a sample. Insensitive to the band's thickness; reads
   "complete circumferential" the way a pathologist does; constant memory.
2. Boundary pixels: the fraction of the 1-pixel outer ring above the threshold. Rejected: a
   membrane 1 to 2 pixels inside the boundary, usual after radius growth, reads as absent.
3. Band fraction: the fraction of band pixels above the threshold. Rejected: a thin stain all
   round a 3-pixel band reads 0.33 when the ring is complete.

## The band

Let W = `membraneWidthPx`. A pixel of a cell is **outside** another pixel's cell when it is
not that cell's pixel: a pixel of another cell, a blocked or unassigned pixel, a pixel beyond
the level. A cell pixel q that is not a nucleus pixel is **membrane** when some pixel r
outside the cell has (r.x − q.x)² + (r.y − q.y)² ≤ (W + ½)², that is, when q's centre lies
within W of the cell's edge, which runs half a pixel beyond the outermost centres. With W = 1
the band is the cell's 8-connected outline; the discs are round for larger W. The nucleus's
pixels are never membrane: where the nucleus touches the boundary, the boundary is nucleus.
The **cytoplasm** is the cell's pixels that are neither nucleus nor membrane.

The test is a scan of the disc of offsets with dx² + dy² ≤ (W + ½)², precomputed once, over
the tile's component labels, O(W²) per cell pixel and no new per-pixel memory. The cell's
own pixels are the component's pixels that the one-piece rule kept (cell-expansion.md §4),
so a piece that was dropped is outside.

**Halo.** A cell's pixels lie within `maximumNucleusSizePx` + `radiusPx` of its tile, and the
band test looks W further. For r to be judged "outside" correctly, r must be assigned exactly,
which needs every nucleus within `radiusPx` of r in view with all its pixels: the halo becomes
2 · size + 2 · radius + W (with W = 0 when no width is given). The oversize argument of §8 is
unchanged (a competitor that leaves the halo still shows a side longer than size).

## Completeness

With `membraneThreshold` T set and `membranePlane` i chosen, for each cell:

1. The nucleus centroid c = the mean of the nucleus pixels' centres (x + ½, y + ½), in halo
   coordinates. A cell holds its anchor pixel, so the nucleus is not empty.
2. Each membrane pixel q goes to the sector k = ⌊36 · (atan2(q.y + ½ − c.y, q.x + ½ − c.x) + π)
   / 2π⌋, clamped to 0..35. Within the sector, plane i's samples that are not NaN are summed.
3. A sector **holds** the cell when it has at least one sample; it is **stained** when its
   mean is ≥ T. `membrane.completeness` = stained / holding sectors, in 0..1.
4. No holding sector (no membrane pixel, or every one NaN on plane i): the measurement is
   absent, like a mean over an empty compartment.

Sectors the nucleus fills to the boundary, or that the limit or the radius cut off, hold
nothing and drop out of the denominator; the document says so, since a cell at the tissue edge
is then judged on the boundary it has.

Both passes run per cell over the bounding box of its outer ring (the traced ring's vertices,
in pixel-corner coordinates, give it), in row-major order, inside the emission's `decorate`
hook, with one 36-entry sum-and-count array reused for every cell. Membrane and cytoplasm sums
are accumulated directly, each over its own pixels in row-major order, not by subtraction, so
each mean is the row-major double sum the documentation promises. The nucleus sums stay as
today.

## Parameters

| Key | Type | Default | Range / rule |
|---|---|---|---|
| `membraneWidthPx` | int | absent (no membrane compartment) | 1 to 32, analysis-level pixels; recorded only when set |
| `membranePlane` | int | 0 | 0 to 2; refused without `membraneWidthPx` ("parameter 'membranePlane' applies only with membraneWidthPx"); refused when the input has fewer planes ("membranePlane 2 but the input has 1 planes", where the plane count is checked today); recorded only when set |
| `membraneThreshold` | double | absent (no completeness) | finite; refused without `membraneWidthPx`; recorded only when set |

Why 32: the scan is O(W²) per pixel and a membrane is 1 to 2 µm, so 8 pixels at 0.25 µm; 32
leaves room for coarse pixels and keeps the halo growth small. Typed API on
`ExpandCellsParameters`, after the pattern of `intensityCeiling`: `membraneWidthPx(int32_t)`,
`hasMembraneWidthPx()`, `membraneWidthPx()`; `membranePlane(int32_t)`, `membranePlane()`
(0 when unset); `membraneThreshold(double)` (refuses a non-finite value), `hasMembraneThreshold()`,
`membraneThreshold()`. The bag spellings are the keys above. Both growth modes accept them.

## Measurements

Set whatever the selection says, like the other compartments', only when a width is set:

| Name | Unit | Meaning |
|---|---|---|
| `membrane.area` | `SquarePixels` | membrane pixel count times the level scale squared |
| `membrane.plane.<i>.mean` | `Intensity` | mean of plane i over the membrane; absent with no sample |
| `membrane.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` only; as the others |
| `membrane.completeness` | `Dimensionless` | with `membraneThreshold` only; as defined above |

`cytoplasm.*` are then over the cytoplasm as redefined. `nucleus.fraction` becomes the nucleus
pixel count over the cell's pixel count, which is the present value when no width is set.
`cell.*` are unchanged (nucleus + cytoplasm + membrane = the cell).

## Exactness under tiling

Every cell is measured whole by the tile that holds its anchor, over a halo that, with W,
holds every pixel the band test reads, assigned as the whole level would assign it. The
centroid, the sectors and the sums depend only on the cell's pixels, the plane's samples and
the fixed sector count, in a fixed order. `atan2` is evaluated on identical arguments at
every tile size. So cells, measurements and edges are identical at tile sizes 64, 100 and
257, which the existing invariance tests extend to a membrane configuration.

## Working set

No new per-pixel or per-region memory: the disc offsets and the sector array are constants of
the call. The declared figure stays 509 bytes per halo'd pixel; the declared halo grows by W,
which the pipeline's accounting takes from `halo()`. The meter test gains a membrane
configuration on the adversarial inputs.

## Documentation

cell-expansion.md: §3.3 the three rows, §7 the table and a new §7.1 "The membrane band and
completeness" (band, sectors, what drops out, choosing W and T: W from the membrane's
thickness in analysis-level pixels, T from the marker plane's value on stained membranes,
read from a run without a threshold as `membrane.plane.<i>.mean` over cells one judges
positive), §8 the halo, §11 choosing parameters, §12 validation. SDS 06 §6.7
`segment.expand_cells`: parameter table and measurements. requirements.md: UR-SEG-17 (Should)
and "Changes in 0.33". traceability.md: the new tests under UR-SEG-17. roadmap-mcp.md row 1.5
marked done. Catalog descriptor rows for the three parameters.

## Tests (what must be pinned)

- Parameters: round trip by name and typed; the refusals (plane or threshold without width;
  width 0 and 33; non-finite threshold; plane beyond the input's planes); recorded only when set;
  moved-from refused.
- A disc nucleus grown by the radius with W = 1: the membrane is the 8-connected outline of
  the cell, hand-counted; W = 3 against a brute-force band computed from the cell's pixels by
  the (W + ½)² rule; nucleus + cytoplasm + membrane pixel counts = the cell's; `nucleus.fraction`
  equals nucleus over the cell's pixel count.
- Two touching cells: the band of each runs along their shared border.
- Completeness: a plane that is high on the band's right half only → 0.5 with 36 sectors
  (hand-derived within the sector quantisation; pin the exact value); high everywhere → 1;
  nowhere → 0; a nucleus touching the limit → the cut sectors drop out (pin the value); every
  band sample NaN → absent; no width → no `membrane.*` and the present cytoplasm numbers.
- A run with W set equals one without it in every `nucleus.*` and `cell.*` number.
- Tiling invariance at 64, 100 and 257 with W = 3 and a threshold, in both growth modes; the
  non-integer level-scale test with W.
- Working set bounded with W on the adversarial inputs; catalog mirrors the operation.
- Stage round trip through a workspace with the three keys.

## Left to the builder

The exact refusal messages beyond those quoted; the disc-offset and sector-array types; where
the per-cell passes live (a helper in `expand_cells.cpp` or a detail header, with its own
brute-force test if a header); the order of the descriptor rows.
