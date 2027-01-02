# SlideIO Processor — User Requirements

| | |
|---|---|
| **Document** | User Requirements Specification |
| **Project** | `slideio-processor` |
| **Version** | 0.41 (draft) |
| **Date** | 2027-01-02 |
| **Status** | For review |

**Changes in 0.41** — **UR-SEG-21 added**, spots under the objects of another layer: per
object and per plane of a chain the number of blob-response maxima, the sum and mean of
the plane at them, and the ratios of the counts of chosen planes. It is the operation
`measure.spots` (SDS `06-algorithm.md` §6.8), so the v1 catalog becomes thirty-nine
operations. Design `superpowers/specs/2027-01-02-spot-detection-design.md`. No
requirement was renumbered.

**Changes in 0.40** — **UR-SEG-20 added**, texture planes: the four texture families of
UR-SEG-19 over a square window at every pixel of the analysis level, stored as an
ordinary raster. It is the operation `pixel.texture` (SDS `06-algorithm.md` §6.8), so the
v1 catalog becomes thirty-eight operations. Design
`superpowers/specs/2027-01-02-texture-planes-design.md`. No requirement was
renumbered.

**Changes in 0.39** — **UR-SEG-19 added**, texture under the objects of another
layer: the Haralick co-occurrence statistics, the local binary pattern histogram, the
grey-level entropy and the mean local standard deviation of each plane of a chain, per
object. It is the operation `measure.texture` (SDS `06-algorithm.md` §6.8), so the v1
catalog becomes thirty-seven operations. Design
`superpowers/specs/2027-01-01-texture-measurements-design.md`. No requirement was
renumbered.

**Changes in 0.38** — **UR-SPA-4 added**, layer overlap: each object is compared with the
objects of another layer and gets its intersection over union with the best match, the
best match's share of it, the number that overlap it and the share they cover together.
It is the object rule `object.overlap` (SDS `06-algorithm.md` §6.11), so the v1 catalog
stays at thirty-six operations. Design
`superpowers/specs/2027-01-01-layer-overlap-design.md`. No requirement was
renumbered.

**Changes in 0.37** — **UR-SPA-3 added**, density rasters: the selected objects are
binned into a coarse grid, which is written as a raster that a later stage reads
back. It is the object rule `object.density` (SDS `06-algorithm.md` §6.11), so the
v1 catalog stays at thirty-six operations. **UR-STG-14 amended**: an object stage
writes a raster when its rule writes one. Design
`superpowers/specs/2027-01-01-density-rasters-design.md`. No requirement was
renumbered.

**Changes in 0.36** — **UR-SEG-18 added**, the merging of stored objects: objects
selected by query that touch, or lie within a distance, are joined transitively and
emitted whole or segmented again by a chain, each result linked to every source by
derived-from. It is a setting of an action of `segment.refine_objects` (SDS
`06-algorithm.md` §6.7), so the v1 catalog stays at thirty-six operations. The note
of UR-SEG-11 on merging now points to it. Design
`superpowers/specs/2026-12-31-object-merging-design.md`. No requirement was
renumbered.

**Changes in 0.35** — **UR-SPA-2 added**, the relation of objects to the regions of
another layer: each object is attached by a parent edge to the region that holds its
anchor pixel and gets signed distances to a region boundary. It is the object rule
`object.relate` (SDS `06-algorithm.md` §6.11), so the v1 catalog stays at thirty-six
operations. An object stage may now assert parent edges (UR-STG-3, UR-STG-14). Design
`superpowers/specs/2026-12-31-region-relation-design.md`. No requirement was
renumbered.

**Changes in 0.34** — **UR-SPA-1 added**, the neighbourhood of an object: the
objects within a radius of it, edge to edge, those that touch it and the distance to
the nearest, over a pool that can be another layer or one class. It is the object
rule `object.neighbours` (SDS `06-algorithm.md` §6.11), so the v1 catalog stays at
thirty-six operations. Design
`superpowers/specs/2026-12-31-neighbour-queries-design.md`. No requirement was
renumbered.

**Changes in 0.33** — **UR-SEG-17 added**, the membrane as a third compartment of a
cell and its completeness: a band of a caller-given width inside the cell's boundary,
measured as the nucleus and the cytoplasm are, and the share of the ring around the
nucleus that is stained. Both are parameters of `segment.expand_cells` (SDS
`06-algorithm.md` §6.7), so the v1 catalog stays at thirty-six operations. Design
`superpowers/specs/2026-12-31-membrane-compartment-design.md`. No requirement was
renumbered.

**Changes in 0.32** — **UR-SEG-16 added**, the growth of objects into cells by
propagation: a pixel goes to the object with the cheapest path over an intensity
plane, so that neighbouring cells meet at the dim gap between them and not at the
bisector. A caller may give a ceiling, above which a sample counts as the ceiling
in a path's cost, so that the soft edge of a densely stained nucleus does not hold
its cell back. Propagation is a growth mode of `segment.expand_cells` (SDS `06-algorithm.md`
§6.7), so the v1 catalog stays at thirty-six operations. Designs
`superpowers/specs/2026-12-30-cell-propagation-design.md` and, for the ceiling,
`superpowers/specs/2026-12-30-propagation-intensity-ceiling-design.md`. No
requirement was renumbered.

**Changes in 0.31** — **UR-PIX-13 and UR-SEG-15 added**, the seeding of nuclei
from intensity structure: a scale-normalised blob response of a plane over one or
more scales, and its local maxima as one-pixel objects, which a watershed can take
as markers through the existing raster binding. Design
`superpowers/specs/2026-12-29-blob-seeding-design.md`. No requirement was
renumbered.

**Changes in 0.30** — **UR-CLS-2 added**, the third part of the scoring chain:
the regions of a layer are scored from the classes asserted on a cell layer, and
any selection of cells is summarised the same way. **UR-RES-22 amended**: the
value of an object can be the value one named stage asserted. Design
`superpowers/specs/2026-12-28-scoring-chain-design.md` §6.4. No requirement was
renumbered.

**Changes in 0.29** — **UR-RES-22 added**, the second part of the scoring chain:
a selection of objects is summarised in one query, grouped by label, parent or the
regions of a layer. **UR-SEG-5 amended**: the per-channel intensity statistics gain
the integrated intensity, the sum of the samples over the object's level-0 pixel
area. The object query gains the spatial predicate `AnchorInside`, which selects
the objects whose anchor pixel a polygon holds. **UR-SEG-12 and UR-SEG-14** name
the integrated intensity among their figures. Design
`superpowers/specs/2026-12-28-scoring-chain-design.md` §6.2 and §6.3. No
requirement was renumbered.

**Changes in 0.28** — **UR-STG-14 and UR-CLS-1 added**, the first part of the
scoring chain: a stage can select the objects of one layer and run a rule over
them in place of a pipeline, and the first such rule sorts objects into classes
by cutoffs of a measurement. **UR-EXE-10 amended**: a stage's counters gain the
keys `objectsAnnotated` and `objectsSkipped`, 0 for a stage with a pipeline or an
import. Design `superpowers/specs/2026-12-28-scoring-chain-design.md` §6.1. No
requirement was renumbered.

**Changes in 0.27** — **UR-RES-20, UR-RES-21, UR-STG-3, UR-ALG-9 and UR-EXE-10
amended**, an
import file is validated (opened, parsed, and its labels checked under a strict
policy) before an earlier import's objects are discarded, and a cancellation
before the run starts changes nothing (UR-RES-20, UR-EXE-10), a TIFF without
`SamplesPerPixel` is read as a one-channel label mask (SlideIO 7c8be4d;
UR-RES-21), a level-0 restriction layer is no longer dilated, so a stage
restricted to it admits exactly the objects whose anchor pixel the layer's objects
cover under the fill rule, which for outlines along pixel lines means exactly the
anchors inside them (edge objects one pixel of the run's level outside were
admitted before;
UR-STG-3), and a factory's parameters are described through one visit
(`OperationFactory::forEachParameter`, a new virtual on an exported class, an ABI
change; UR-ALG-9). Design
`superpowers/specs/2026-12-27-phase0-followups-design.md` §B1-§B5. No requirement
was renumbered.

**Changes in 0.26** — **UR-PIX-10, UR-PIX-11, UR-PIX-12, UR-SEG-13, UR-SEG-14,
UR-RES-20, UR-RES-21 and UR-STG-13 added**, the second part of the foundations
for a server that an agent drives: arithmetic on planes, rescaling against a
whole-slide range, a bound raster as the planes of a chain, contours of a
foreground beside contours of values, intensity measured under the objects of
another layer, and the import of a GeoJSON file or a label mask as a stage. The
v1 catalog grew by four operations, from thirty to thirty-four: `pixel.math`,
`pixel.rescale`, `pixel.from_auxiliary` and `measure.intensity` (SDS
`06-algorithm.md` §6.10). **UR-EXE-10 amended**: it names the keys of a stage's
counters, eleven with the three an import counts. §15 says how the result of
external inference enters. Design
`superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md` §6.4 to §6.6.
No requirement was renumbered.

**Changes in 0.25** — **UR-ALG-9, UR-EXE-10 and UR-API-8 added**, the first part
of the foundations for a server that an agent drives: every registered operation
describes itself as JSON with a JSON Schema of its parameters, a cancelled stage
is recorded as such with an outcome and the run's counters (store format version
3), and a workspace describes itself as one JSON object. Design
`superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md` §6.1 to §6.3.
No requirement was renumbered.

**Changes in 0.24** — **UR-SEG-12 added**: a stage can grow every object of a
layer, the nuclei, into a cell by a radius, stopped by neighbouring cells, by an
optional limit raster and by nuclei larger than a declared size, the result
identical at three tile sizes, each nucleus linked to its cell by a parent edge,
and each cell carrying measurements of its nucleus, its cytoplasm and itself.
The v1 catalog grew by one operation, from twenty-nine to thirty:
`segment.expand_cells` (SDS `06-algorithm.md` §6.7, §6.10). The framework
gained the means: a producer names the edge its provenance tags assert,
`EmitEdge` (a derived-from edge, a parent edge from the tagged object to the
stored one, or none), and a tagged object is admitted by its tag's anchor
rather than its own where the producer asks (SDS `05-pipeline.md` §5.1, §5.5),
and the stage runner's layer gate checks each kind of edge (SDS
`04-workspace.md` §4.4). Design
`superpowers/specs/2026-12-11-cell-detection-design.md`. No requirement was
renumbered.

**Changes in 0.23** — **UR-SEG-11 added**: a stage can revisit the objects an
earlier stage stored, selected by an object query, and replace each one no
larger than a declared size by what a caller-declared chain of operations
segments inside it (none, one or several objects), the result identical at
three tile sizes and each refined object linked to its source by the
derived-from relation (UR-RES-16). The v1 catalog grew by two operations, from
twenty-seven to twenty-nine: `segment.refine_objects` and
`pixel.distance_weight`, the surface the usual action's watershed floods (SDS
`06-algorithm.md` §6.4, §6.7, §6.10). The framework gained the means: a layer
read as a raster through an `ObjectQuery`, recorded in the stage record under an
optional `query` key (SDS `04-workspace.md` §4.2, §4.4; `01-core.md` §1.9),
a provenance tag on emitted objects that the run turns into derived-from edges
(SDS `05-pipeline.md` §5.1, §5.5), and `BlockChain`, a chain of catalog
operations evaluated on an in-memory block (SDS `05-pipeline.md` §5.12). The
measurement kind `PlaneMean`, `plane.<i>.mean` over a segmenter's input planes,
is opt-in and in no standard selection, so every existing output is unchanged
and UR-SEG-5 needs no amendment (SDS `06-algorithm.md` §6.8). Design
`superpowers/specs/2026-12-10-object-refinement-design.md`. No requirement was
renumbered.

**Changes in 0.22** — **UR-SEG-5 amended**: it gains two dimensionless shape
figures, `compactness` (perimeter / √area) and `smoothness` (perimeter /
bounding-box perimeter), the Baatz & Schäpe terms `segment.multiresolution`
merges by, recorded under the `Shape` measurement kind by the segmenters that
take a `measurements` selection (`segment.connected_components`,
`segment.watershed`, `segment.multiresolution`; SDS `06-algorithm.md` §6.8;
design `superpowers/specs/2026-12-10-shape-measurements-design.md`). An
amendment, not a new requirement.

**Changes in 0.21** — **UR-SEG-9 amended and answered**: the seed scale is
"declared by the caller, *or derived from the memory ceiling and reported with
the result*". The v1 catalog grew by one operation, `segment.multiresolution`,
from twenty-six to twenty-seven: partition-seeded Baatz & Schäpe region merging
as a global-context operation (SDS `06-algorithm.md` §6.7, §6.10; design
`superpowers/specs/2026-10-12-multiresolution-segmentation-design.md`, with its
amendments of 2026-12-06). When the caller gives no seed scale, validating the
run derives the finest one whose region graph fits the memory ceiling, and
`Pipeline::resolvedParameters` reports it (SDS `05-pipeline.md` §5.1, §5.5);
recording it on the stage record is a follow-up. The amendment, not a new
requirement, because what the clause protects, a seed scale the caller can see
and a request finer than it refused, is unchanged; a derived scale is the
answer UR-EXE-2 needs, since at a fixed scale the graph grows with the slide.
The 0.11 entry's "first **Should** with no entry in the v1 catalog" stays as
written: it records what was true then. Open question 7's resolution is amended
accordingly: the two columns of SDS 06 §6.10 exhaust each other again. No
requirement was added or renumbered.

**Changes in 0.20** — **UR-SEG-6 amended**: calibrated units use the resolution
metadata reported by SlideIO, *or the pixel size the caller sets on the workspace*.
Plain TIFF files often carry a 72 or 96 dpi default in place of a real pixel size,
which SlideIO reports and the library used, so a 230-pixel nucleus measured 28
million um^2. The caller can now give the level-0 pixel size when creating or
opening a workspace (and to `SlideRun`); it is stored in the workspace, replaces the
scene's value in the micrometre measurements, in `OperationContext::pixelSizeMicrons()`
and in the resolution tag of the label-mask and raster TIFF exports, and a change
marks every stage stale (UR-STG-8). No requirement was added or renumbered. Decided
(§17 table; design `superpowers/specs/2026-12-05-pixel-size-override-design.md`): the
override lives on the workspace, not in the pipeline file; the library does not guess
a pixel size; exports do not check staleness.

**Changes in 0.19** — **UR-PIX-5 amended**: the thresholding it requires is now
"fixed, Otsu (2 to 5 classes), percentile, and adaptive/local", and its
acceptance covers every global method, not Otsu alone: a threshold computed over
a streamed whole slide equals the one computed from a full in-memory histogram
of the same slide. The amendment, not a new requirement, because the new
methods answer the same need, a cut-off taken from the slide's own histogram
instead of one fixed value (design:
`superpowers/specs/2026-12-03-histogram-thresholds-design.md`). The v1 catalog
grew by two operations, `pixel.threshold_multi_otsu` and
`pixel.threshold_percentile`, from twenty-four to twenty-six (SDS
`06-algorithm.md` §6.5, §6.10). `pixel.threshold_otsu` is unchanged, so a
recorded configuration replays as it did. No requirement was renumbered.

**Changes in 0.18** — **UR-SEG-10 added**: tissue regions' outlines can be
simplified to a caller-given tolerance and their small holes removed, the
result valid, its identity unchanged and invariant to tiling. A note under
UR-SEG-4 records that the stored contour is the traced one unless that
simplification is requested. `segment.tissue_detect` gained two parameters,
`simplifyTolerancePx` and `minimumHoleAreaPx`, both off by default so a recorded
configuration is what it was; the catalog is unchanged at twenty-four
operations, and no requirement was renumbered (SDS `06-algorithm.md` §6.7,
`05-pipeline.md` §5.1).

**Changes in 0.17** — **UR-SEG-8 amended**: rejecting an input whose
separation needs evidence beyond the declared reach stays the default, but the
caller may instead declare that foreground beyond the reach is left out of
every object, provided the result stays invariant to tile size and the run
reports how much was left out (SDS `06-algorithm.md` §6.2, §6.7). Its
acceptance criteria gained the matching check: three tile sizes give identical
objects and identical counts of what was left out. `segment.watershed` gained
the parameter, `unreachedForeground`; the catalog is unchanged at twenty-four
operations, and no requirement was renumbered. A note records that the
watershed's tile invariance is verified by tests rather than proven.

**Changes in 0.16** — **UR-PIX-9 added**: the removal of objects larger than a
caller-declared size from a binary mask, so that a stained area too large to be
a nucleus is dropped before `segment.watershed` instead of failing its reach
check (SDS `06-algorithm.md` §6.4, §6.10). The v1 catalog grew by one
operation, `pixel.remove_large_objects`, from twenty-three to twenty-four.
No requirement was renumbered or changed.

**Changes in 0.15** — `segment.tissue_detect` gains a fluorescence mode
(channel maximum over a fixed or whole-slide triangle cut-off); UR-SEG-1's
wording is unchanged.

**Changes in 0.14** — **UR-PIX-7 and UR-PIX-8 added**: a Euclidean distance
transform of a binary mask, clamped at a caller-declared maximum, to be the
input of `segment.watershed`; and the filling of holes in a binary mask up to a
caller-declared size (SDS `06-algorithm.md` §6.4, §6.10). The v1 catalog grew by
the two operations, `pixel.distance_transform` and `pixel.fill_holes`, from
twenty-one to twenty-three. `segment.watershed` gained an optional marker
floor, `minimumMarkerValue`, under UR-SEG-8, and its reach failure now names
the failing pixel and the settings that avoid it; no requirement changed for
either. Nothing else was renumbered or changed.

**Changes in 0.13** — **the question 7 resolution amended**: the v1 catalog is
twenty-one operations, not twenty-two. `measure.object_measurements` is
withdrawn because the segmentation operations measure their own objects as each
is finished (SDS `06-algorithm.md` §6.8, §6.10). No requirement was added,
renumbered or changed.

**Changes in 0.12** — **UR-BLD-7 gains a development route**: until a SlideIO
release carries the scene-source seam (`ISceneSource`, `SceneMetadata`,
`makeScene`, merged in SlideIO PR #86), SlideIO is a git submodule pinned to a
commit, built and installed to a local prefix, and consumed through
`find_package(slideio)` exactly as a released package would be. The
requirement's text is unchanged. Open question 2 is narrowed accordingly.
**Question 3's conditions updated**: the plan has landed (SlideIO PR #86,
merged 2026-10-17), and the `initializeSceneBlock` fix has partly landed with
it (a block is typed by the first channel requested; rejecting a mixed-type
request on every driver is filed as SlideIO #90); the `makeTransformationCopy`
defect is filed as SlideIO #89. The row now also states when the closure is
reopened while (2) and (3) are open, which it did not say before.
**Open question 16 closed**: OME-TIFF does not accept a channel range of mixed
types. No requirement was renumbered.

**Changes in 0.11** — **UR-SEG-9 added**: scale-controlled region
segmentation, carrying a declared seed-scale bound in the shape of UR-SEG-8's
declared reach. It is the first requirement in this document added on a design
assessment rather than a documented user need, and the first **Should** with no
entry in the v1 catalog — both recorded in the requirement itself rather than
smoothed over, because the second is a decision someone has to take before v1
ships. Open question 7's resolution is amended accordingly: the two columns of
SDS 06 §6.10 no longer exhaust each other. No existing requirement was
renumbered or changed.

**Changes in 0.10** — **measurements 1 and 2 taken**, closing the two items
question 4's resolution left open. No requirement is added or renumbered. The
question 4 row records the results; **UR-EXE-8 gains a note making annotation
write order an explicit condition of its budget**, because that one factor
measured 24.6× — larger than anything else bearing on the requirement. The
schema consequences, including two `WITHOUT ROWID` annotation tables and
interned measurement names, are in SDS 03 §3.7 and §3.12.

**Changes in 0.9** — **UR-EXE-8 and UR-EXE-9 added**, setting the first
absolute performance bars in this document: 30 minutes for segmentation and
classification of the reference slide at the reference object count, and a
concurrency claim for batch. **Open questions 4, 9 and 10 closed.** The bar
makes the store's physical-key scheme a correctness-of-schedule matter rather
than an optimisation — SDS 03 amended accordingly — and resolves question 9 as
one slide per workspace, because batch needs independent single-writer stores.
Two measurements remain before SDS 03 is frozen and are named in the resolution.

**Changes in 0.8** — **open question 3 closed** on a direction rather than a
verdict: SlideIO gains a public extension seam and `slideio-processor`
implements it. Assumption 2 rewritten to say what is actually true of the
`Scene` contract — stable, and until now closed to out-of-tree implementation.
Three conditions on which the closure depends are recorded with it, two of them
upstream defects that must be filed and fixed. Question 16 added for the
mixed-channel-type limit on `convertScene`, which the closure bounds but does
not resolve. No requirement was added, renumbered or changed.

**Changes in 0.7** — **persisted rasters** added to the design: a stage may
write a pyramidal TIFF held beside the store, attributed to it, discarded with
it, and read by a later stage through the same auxiliary-input path as a
rasterised layer (SDS `03-storage.md` §3.8). Recorded here because it adds a
fifth staleness path and changes what UR-STG-9 archives. Partially covered by
UR-RES-7 and needing a requirement of its own — see the open action below. No
requirement was added, renumbered or changed.

**Changes in 0.6** — **UR-SEG-8 added**, requiring separation of touching
objects with a caller-declared, enforced reach bound. This closes the
traceability gap recorded in 0.5: `segment.watershed` was the only catalog
entry with no parent requirement. The requirement states a capability rather
than naming watershed, so the design retains freedom to satisfy it otherwise.
This is the first requirement added since 0.1; no existing requirement was
renumbered or changed.

**Changes in 0.5** — the question 7 resolution amended: `segment.watershed`
(marker-controlled) is **in** v1, reversing the exclusion recorded in 0.4,
which rested on an argument true only of unseeded watershed. The catalog is
twenty-two operations. Multi-resolution coarse-to-fine processing becomes a
supported pattern through a new auxiliary raster input. Watershed is the first
catalog entry with no parent requirement, recorded below as needing one before
implementation. No requirement was added, renumbered or changed.

**Changes in 0.4** — open question 7 resolved: the v1 algorithm catalog is
closed at twenty-one operations, enumerated in `superpowers/specs/sds/06-algorithm.md`
§6.10, with watershed and superpixel segmentation explicitly excluded and their
reasons recorded. Resolving it surfaced a conflict between UR-PIX-3's
acceptance criterion and Canny's hysteresis stage, added as open question 15.
No requirement was added, renumbered or changed.

**Changes in 0.3** — open question 8 resolved: the v1 standard label
vocabulary is fixed at ten labels, specified in `superpowers/specs/sds/02-config.md`
§2.2, and external ontology identifiers are deferred with their storage and API
surface reserved. The resolved-questions table records the reasoning, including
why the question's own "downstream of question 7" rule did not survive contact
with the algorithm catalog. No requirement was added, renumbered or changed.

**Changes in 0.2** — merged section 9a, *Observation* (UR-OBS-1 to UR-OBS-7),
from `requirements-9a-observation-draft.md`, with its three amendments: the
§15 non-goal on concurrent readers becomes a requirement, UR-STG-5 gains a note
distinguishing an observer from a later stage, and UR-QA-3 gains an informative
note on anchor-derived identifiers. Open questions 12 to 14 added. No existing
requirement was renumbered, and no normative text outside those three places
was changed.

---

## 1. Purpose and scope

`slideio-processor` is an open-source, cross-platform C++ library providing **a
catalog of image-processing algorithms for images larger than memory** — in the
spirit of OpenCV, but where every algorithm is scale-aware by construction.

The user picks algorithms and composes them; the library handles tiling, halos,
memory budgeting, threading and persistence. An algorithm behaves the same on a
1,000-pixel thumbnail as on a 10-billion-pixel slide, and the caller writes the
same code either way.

The catalog covers pixel-level filtering, segmentation and object extraction,
and multi-stage analysis over whole slides.

The library is a **separate project that depends on** the
[SlideIO](https://github.com/Booritas/slideio) reader library. SlideIO supplies
format decoding, zoom pyramids and the `Scene` raster abstraction; this project
supplies computation over them. It is versioned and released independently.

**In scope for v1:**

- Pixel-level filtering (colour transforms, stain deconvolution, convolution
  filters, morphology, thresholding).
- Segmentation and object extraction (tissue detection, labelling, contour
  extraction, per-object measurement).
- Multi-stage analysis, in which successive stages (for example background
  extraction, then nucleus extraction, then cell extraction) consume the
  objects produced by earlier stages, with durable results that survive
  interruption between stages.

Object counts at this scale are substantial: a single slide may contain on the
order of **ten million cells**. Results are therefore held in a persistent,
spatially-indexed store and read through streaming queries; they are never
required to fit in memory. This is a defining constraint of the design, not an
optimisation.

### No fixed limits

**The library shall impose no limit of its own on image dimensions, pixel count,
channel count, or object count.** Where a limit exists it shall be one inherited
from the platform, from SlideIO, or from available storage — never one
introduced by this library's own data structures or arithmetic.

The reference figures used throughout this document are **verification anchors,
not ceilings**: they fix what the test suite must demonstrate, and nothing
about them may be relied on as an upper bound in the design.

**Explicitly out of scope for v1** — see [§15 Non-goals](#15-non-goals).

## 2. Intended use and limitations

**This library is for research use only (RUO). It is not intended for
diagnosis, treatment decisions, or any clinical purpose.**

- **UR-SCOPE-1 (Must)** — The RUO statement shall appear in the repository
  README, the generated API documentation, and the LICENSE-adjacent notices.
  *Acceptance:* the exact statement above is present in all three locations.

- **UR-SCOPE-2 (Must)** — The library shall make no diagnostic claim and expose
  no API named or documented in diagnostic terms.
  *Acceptance:* public-header review confirms no such terms.

> **Note for downstream integrators.** RUO is a deliberate boundary, not an
> oversight. Incorporating this library into a medical device would make it SOUP
> under IEC 62304 and require, at minimum, a safety classification, a risk
> analysis under ISO 14971, and verification records held by the integrating
> manufacturer. Nothing in this repository satisfies those obligations, and this
> document is not a design-control record. Teams considering such use should
> consult Regulatory Affairs before starting.

## 3. Stakeholders

| Role | Interest |
|---|---|
| **Research software engineer** | Primary user. Embeds the C++ library in analysis tooling; needs a clear, stable, binding-friendly API. |
| **Computational pathology researcher** | Consumes results via Python or QuPath; needs interoperable outputs and reproducible numbers. |
| **Library maintainer** | Needs a small, testable core with a public extension point so features arrive as contributions, not forks. |
| **Downstream integrator** | Embeds the library in a larger product; needs stable versioning, a known dependency set, and an honest statement of limitations. |

## 4. Definitions

| Term | Meaning |
|---|---|
| **Slide** | A WSI file, opened through SlideIO; may contain several scenes. |
| **Scene** | SlideIO's raster abstraction: a multi-resolution, possibly multi-channel, 2D/3D/4D image. |
| **Level** | One resolution tier of a zoom pyramid; level 0 is full resolution. |
| **Tile** | A rectangular unit of work read and processed independently. |
| **Halo** | Border pixels read beyond a tile's bounds so neighbourhood operations are correct at tile edges. |
| **Pipeline** | An ordered, lazily-evaluated composition of operations over a source scene. |
| **Operation** | A single processing step implementing the public `Operation` interface. |
| **Object** | A segmented region with geometry, measurements, the layer it belongs to, and an optional class label. Its parent, if any, is a separate edge record rather than a property of the object. |
| **Layer** | A named collection of objects, declared by the workspace. Every layer is either **semantic** or **primitive**. A layer is normally produced by a single stage, but need not be. |
| **Semantic layer** | A layer whose objects represent a kind of entity at a level of containment (e.g. `tissue`, `cells`, `nuclei`). Semantic layers are ordered into a branching hierarchy rooted at the **pixel layer**, and only they take part in parent edges. |
| **Primitive layer** | A layer whose objects are geometric constructs with no entity meaning of their own — superpixels, watershed basins, connected components, contour fragments. Primitive layers are arbitrary: any number, in no order, outside the hierarchy. Semantic objects may record which primitives they were built from (UR-RES-16). |
| **Pixel layer** | The root of the semantic hierarchy: the pixels of the source scene. It holds no objects. |
| **Class label** | The classification of an object *within* its layer — `tumour` or `stroma` inside `tissue`, `mitotic` inside `nuclei`. Distinct from the layer, which says what kind of thing the object is. |
| **Label vocabulary** | The set of class labels a store may use: the library's documented, versioned **standard vocabulary**, plus any labels a workspace has added locally. One vocabulary per store, global — it is not scoped or subsetted by layer. |
| **Object store** | The persistent, spatially-indexed store holding all objects produced for a slide. |
| **Cursor** | A forward-only, bounded-memory iterator over the results of an object-store query. |
| **Stage** | A named unit of analysis (e.g. `background`, `nuclei`, `cells`) that consumes a source scene and, optionally, the objects of earlier stages, and produces objects of its own. |
| **Workspace** | The durable artifact binding a slide to its object store and the recorded state of every stage. |
| **Channel data type** | The numeric type of one channel's samples, per SlideIO's `DataType`: `Byte`, `Int8`, `UInt16`, `Int16`, `UInt32`, `Int32`, `UInt64`, `Int64`, `Float16`, `Float32`, `Float64`. A scene may use a different type for each channel. |
| **Reference slide** | A **verification anchor, not a limit**: a brightfield WSI of 100,000 x 80,000 px, 3 x 8-bit channels (~24 GB uncompressed, 8x10^9 pixels). Used to fix what the test suite must demonstrate. |
| **Reference object count** | A **verification anchor, not a limit**: 10 million objects in a single stage for one slide. |

---

## 5. Image access, scale and pixel types

### 5.1 Image size

- **UR-IMG-1 (Must)** — The library shall impose no limit of its own on image
  dimensions or pixel count. Any limit shall be one inherited from SlideIO, the
  platform, or available storage.
  *Acceptance:* no compile-time or runtime constant in the library caps image
  dimensions or pixel count; a documented review confirms this.

- **UR-IMG-2 (Must)** — **All pixel counts, areas, linear indices, histogram
  bins, accumulators and object counts shall use 64-bit arithmetic.** 32-bit
  arithmetic overflows at 2.1x10^9, which the reference slide already exceeds
  at 8x10^9 pixels; larger slides exceed it by more.
  *Acceptance:* a test processes an image whose pixel count exceeds 2^31 and
  asserts that reported areas, counts and statistics are correct; a static check
  confirms no 32-bit accumulator on a pixel-count or area path.

  > SlideIO's own `Rect` and `Size` are `int32_t`, bounding each axis at about
  > 2.1x10^9 pixels — far beyond any real slide, so not a practical constraint.
  > The constraint that bites is *area*, which is the product of two such axes
  > and overflows immediately. This is the concrete, testable content of "no
  > restriction on size".

- **UR-IMG-3 (Must)** — The library shall process slides whose full-resolution
  raster exceeds available RAM, without requiring the whole slide to be
  resident, for images of any size.
  *Acceptance:* the reference slide is processed end-to-end on a machine with
  8 GB RAM.

- **UR-IMG-4 (Must)** — The library shall use the source slide's zoom pyramid,
  reading from the coarsest level that satisfies the requested output resolution
  rather than decoding level 0 and downsampling.
  *Acceptance:* for a request at 1/16 resolution on a slide with a matching
  level, instrumentation shows no level-0 decode.

- **UR-IMG-5 (Must)** — Processing shall be restrictable to a region of
  interest, expressed either as a rectangle in slide coordinates or as polygon
  geometry imported per UR-RES-8.
  *Acceptance:* processing an ROI reads only tiles intersecting it; results
  match those obtained by processing the whole slide and cropping.

### 5.2 Channels

- **UR-IMG-6 (Must)** — The library shall impose no limit of its own on the
  number of channels in a scene, and shall allow operations to select any
  channel subset.
  *Acceptance:* scenes with 1, 3, 5 and at least 64 channels are processed;
  no constant in the library caps channel count.

- **UR-IMG-7 (Must)** — Channel selection and ordering shall be explicit, and
  an operation shall never assume a channel's meaning from its index (for
  example, that channels 0-2 are RGB) unless the scene's metadata states it.
  *Acceptance:* applying an RGB-specific operation to a scene without RGB
  metadata raises a documented error rather than silently misinterpreting
  channels.

### 5.3 Pixel data types

- **UR-IMG-8 (Must)** — The library shall accept scenes using **any of
  SlideIO's channel data types**: `Byte`, `Int8`, `UInt16`, `Int16`, `UInt32`,
  `Int32`, `UInt64`, `Int64`, `Float16`, `Float32`, `Float64`.
  *Acceptance:* a scene of each type is opened, read, converted and stored
  without loss.

- **UR-IMG-9 (Must)** — The library shall place **no restriction of its own** on
  scenes whose channels have different data types from one another. Such scenes
  are rare in pathology but legal in SlideIO's model, and shall be readable,
  selectable and storable without special-casing by the caller.
  *Acceptance:* a scene mixing `Byte` and `Float32` channels is read, its
  channels selected individually and jointly, and per-channel types preserved.

  > Any restriction on mixed types belongs to a **specific algorithm**
  > (UR-ALG-3), never to the library. This is the difference between "the
  > library cannot do this" and "this algorithm requires uniform types across
  > the channels you selected".

- **UR-IMG-10 (Must)** — Reading, channel selection, type conversion, and
  writing to the object store shall be **lossless for every type in UR-IMG-8**,
  regardless of which types the computational backend happens to support.
  *Acceptance:* a round trip through the library of `UInt32`, `Int64` and
  `UInt64` channel data returns bit-identical values.

- **UR-IMG-11 (Must)** — Each algorithm shall **declare the data types it
  supports**. Applying an algorithm to an unsupported type shall raise a
  documented error naming both the algorithm and the type, and pointing at the
  conversion needed. No algorithm shall silently narrow, saturate or lose
  precision.
  *Acceptance:* applying an algorithm to a type it does not declare raises an
  error naming both; no test observes silent conversion.

  > The set of unsupported types is **backend-version-dependent, not
  > architectural**. OpenCV 4's `cv::Mat` has no depth for `UInt32`, `Int64` or
  > `UInt64`; OpenCV 5 adds all three. Declaring support per algorithm rather
  > than hard-coding a global limitation means the gap closes on migration
  > (UR-BLD-4) with no requirement and no API changing — the generated matrix
  > (UR-IMG-12) simply fills in.

- **UR-IMG-12 (Must)** — The supported-type matrix — every operation against
  every data type — shall be documented and generated from the same declarations
  the runtime enforces, so documentation cannot drift from behaviour.
  *Acceptance:* the published matrix is generated by a build step, and a test
  asserts it matches runtime behaviour for every operation and type pair.

- **UR-IMG-13 (Should)** — Explicit type conversion between any two supported
  types shall be available as an operation, with documented rounding and
  saturation behaviour.
  *Acceptance:* conversions are tested at type boundaries (min, max, overflow)
  against the documented behaviour.

## 6. The algorithm catalog

The library's product is a **catalog of algorithms**, in the spirit of OpenCV
but scale-aware by construction. The requirements below apply to every algorithm
in it; sections 7 and 8 list what the catalog must contain.

The library commits to no compatibility with OpenCV's names, parameters or
numerical results. Design freedom is deliberate — but it means each algorithm
carries its own correctness reference (UR-ALG-6) rather than inheriting one.

- **UR-ALG-1 (Must)** — Every algorithm shall be usable on an image of any size
  without the caller writing tiling, halo, memory or threading code. The same
  call shall work unchanged on a thumbnail and on a whole slide.
  *Acceptance:* one code path applies an algorithm to a 1,000 px image and to
  the reference slide; only the input differs.

- **UR-ALG-2 (Must)** — **The caller selects which channels an algorithm
  processes.** Channel selection shall be explicit and uniform across the
  catalog.
  *Acceptance:* every algorithm accepting image input accepts a channel
  selection through the same mechanism.

- **UR-ALG-3 (Must)** — Every algorithm shall declare its **channel arity**:

  | Arity | Meaning | Mixed types across selected channels |
  |---|---|---|
  | **Per-channel** | Applied independently to each selected channel | Always fine — each channel is processed alone |
  | **Joint** | Consumes the selected channels together (e.g. colour deconvolution, RGB to grey) | May be restricted by that algorithm |

  A joint algorithm shall declare whether it requires the selected channels to
  share a data type, and shall raise a documented error naming itself and the
  offending channels when that requirement is unmet.
  *Acceptance:* a per-channel algorithm succeeds on a selection mixing `Byte`
  and `Float32`; a joint algorithm requiring uniform types fails on the same
  selection with an error naming the algorithm and both channels.

  > This is where a type or channel restriction is allowed to live. The library
  > imposes none (UR-IMG-9); an individual algorithm may, and must say so.

- **UR-ALG-4 (Must)** — Every algorithm shall declare the data types it supports
  (UR-IMG-11) and the halo it requires (UR-EXT-3), and the framework shall
  enforce both.

- **UR-ALG-5 (Must)** — Algorithms shall be **composable**: the output of one is
  a valid input to another, without materialising intermediates to disk unless
  the caller asks.
  *Acceptance:* a three-algorithm chain over the reference slide runs within the
  memory ceiling with no intermediate written.

- **UR-ALG-6 (Must)** — Each algorithm shall have a **documented correctness
  reference** — an analytic result on synthetic input, a published reference
  implementation, or a peer-reviewed definition — and a test asserting agreement
  with it within a stated tolerance.
  *Acceptance:* every algorithm in the catalog names its reference in its
  documentation and has such a test.

  > `UR-QA-2` proves that tiling does not change an algorithm's result. It does
  > not prove the result is correct. Since the catalog deliberately takes no
  > numerical compatibility with OpenCV, nothing external supplies that proof,
  > so each algorithm must bring its own.

- **UR-ALG-7 (Should)** — The catalog shall be consistent: algorithms of the
  same kind shall take comparable parameters in a comparable order, and shall
  report errors, progress and cancellation through the same mechanisms.
  *Acceptance:* an API review against a documented convention, applied to the
  whole catalog rather than per algorithm.

- **UR-ALG-8 (Should)** — Each algorithm's documentation shall state its
  supported types, channel arity, halo, and computational complexity in terms of
  pixels processed, so a user can predict cost on a large image.

- **UR-ALG-9 (Must)** — Every registered operation shall **describe itself** as
  JSON: its name, a one-sentence description, its arity, supported types, halo,
  output plane count, origin and correctness reference, and a JSON Schema of its
  parameters with their types and, where they apply, defaults, ranges,
  enumerations and units. A built-in operation shall declare exactly the
  parameters its parser reads, with the parser's defaults. An operation that
  declares nothing is described with no parameter properties.
  *Acceptance:* for every built-in operation, the keys its parser is observed to
  read equal the keys it declares, a required key is refused when absent, and an
  operation is created from its declared defaults
  (`tests/algorithm/test_declarations_oracle.cpp`). A key the parser only tests
  for presence counts as read, and its default is not compared. A parameter whose
  fallback depends on another parameter declares no default. A factory's
  declarations are read through one visit (`forEachParameter`), so a factory that
  swaps its declarations between calls and overrides `forEachParameter` describes
  one consistent set.

## 7. Pixel-processing algorithms

- **UR-PIX-1 (Must)** — The library shall provide colour space conversion
  between the spaces relevant to brightfield pathology (RGB, greyscale, HSV,
  Lab).
  *Acceptance:* round-trip conversion is within a documented tolerance.

- **UR-PIX-2 (Must)** — The library shall provide stain colour deconvolution
  with built-in vectors for at least H&E and H-DAB, and shall accept
  user-supplied stain vectors.
  *Acceptance:* deconvolving a synthetic image composed from known stain
  vectors recovers the component intensities within a documented tolerance.

- **UR-PIX-3 (Must)** — The library shall provide convolution and neighbourhood
  filters: Gaussian blur, median blur, Sobel, Scharr, Laplacian, Canny and
  bilateral filtering.
  *Acceptance:* each filter's whole-slide output matches a single-tile
  reference computation on an image small enough to process in one tile.

- **UR-PIX-4 (Must)** — The library shall provide binary morphology (erode,
  dilate, open, close) with configurable structuring elements.
  *Acceptance:* as UR-PIX-3.

- **UR-PIX-5 (Must)** — The library shall provide thresholding: fixed, Otsu (2 to
  5 classes), percentile, and adaptive/local.
  *Acceptance:* global methods (Otsu, multi-class Otsu, percentile) computed over
  a streamed whole slide match the value computed from a full in-memory histogram
  of the same slide.

- **UR-PIX-6 (Must)** — Operations shall compose into a pipeline whose output is
  itself usable as an input scene.
  *Acceptance:* a two-stage pipeline produces the same result as running the
  stages separately and materialising the intermediate.

- **UR-PIX-7 (Should)** — The library shall provide the Euclidean distance
  transform of a binary mask, up to a caller-declared maximum distance, as the
  input `segment.watershed` needs to separate touching objects.
  *Acceptance:* equals the brute-force distance on synthetic masks, clamped at
  the maximum; identical at three tile sizes.

- **UR-PIX-8 (Should)** — The library shall provide the filling of holes in a
  binary mask, up to a caller-declared hole size.
  *Acceptance:* fills synthetic holes up to the bound, leaves larger holes and
  regions open to the level edge unfilled, and is identical at three tile
  sizes.

- **UR-PIX-9 (Should)** — The library shall provide the removal of objects
  larger than a caller-declared size from a binary mask.
  *Acceptance:* removes synthetic objects above the bound, keeps those within
  it, and is identical at three tile sizes.

- **UR-PIX-10 (Must)** — The library shall provide **per-pixel arithmetic on
  planes**: add, subtract, multiply, divide, minimum and maximum of every plane
  with a constant, with one plane of the input or with one plane of a bound
  raster; and invert, natural logarithm, exponential, absolute value, clip and
  scale of every plane alone. The arithmetic is in double precision. An integral
  output is rounded half away from zero and saturated; a finite result beyond
  the output type's range is saturated; division by zero gives 0. Planes of
  different types shall be refused, as shall a logarithm or an exponential of
  integral samples without a floating output type.
  *Acceptance:* every operation equals a double-precision reference on every
  sample type, with each kind of operand, and tiled output equals untiled output
  (`tests/algorithm/test_math.cpp`).

- **UR-PIX-11 (Must)** — The library shall provide the **rescaling of each plane
  from an input range to an output range**, the input range being the plane's
  smallest and largest finite sample over the whole slide, two percentiles of
  its whole-slide histogram, or two values the caller gives. Under a restriction
  the range is that of the admitted pixels. A plane whose range is empty or a
  single value maps to the low end of the output range. Percentiles of any type
  but the 8- and 16-bit integers need a declared histogram range.
  *Acceptance:* on every sample type the output equals a double-precision
  reference of the affine map, whose range is the exact minimum and maximum or
  the lower edge of the percentile's histogram bin; the output does not depend
  on the tile size; non-finite samples do not widen the range
  (`tests/algorithm/test_rescale.cpp`).

- **UR-PIX-12 (Must)** — A pipeline shall be able to **take its planes from a
  raster bound to the run** in place of the scene's channels: a stored raster, a
  rasterised layer or an image file. A pipeline whose first operation reads no
  scene input shall decode no pixel of the slide, and shall refuse a later
  operation that would measure the scene's intensity.
  *Acceptance:* the planes equal the bound raster bit for bit; a raster whose
  type or plane count differs from the declared one is refused naming the
  binding; the run reads no block of the scene; and a segmentation that selects
  an intensity measurement after it is refused before any pixel is computed
  (`tests/algorithm/test_from_auxiliary.cpp`,
  `tests/pipeline/test_tile_evaluator.cpp`).

- **UR-PIX-13 (Must)** — The library shall provide a **blob response** of a
  plane: the scale-normalised Laplacian of Gaussian over one or more
  caller-given scales, for bright or for dark blobs, giving at each pixel the
  largest response over the scales and the scale that attained it. A constant
  plane shall respond with exactly 0 away from the level's edge.
  *Acceptance:* the response equals a direct double-precision sum of the
  definition; a constant plane gives exactly 0; a Gaussian blob responds most at
  its own width and a disc of radius R at the scale nearest R / √2, the second
  plane naming that scale; output is identical at three tile sizes
  (`tests/algorithm/test_blob_response.cpp`).

## 8. Segmentation and object extraction

- **UR-SEG-1 (Must)** — The library shall provide tissue-versus-background
  detection over a whole slide.
  *Acceptance:* on a labelled test corpus, detected tissue area is within a
  documented tolerance of ground truth.

- **UR-SEG-2 (Must)** — The library shall provide connected-component labelling
  over a whole slide, producing distinct objects with stable identifiers.

- **UR-SEG-3 (Must)** — **Objects that span tile boundaries shall be merged into
  single objects, with geometry and measurements computed as if the slide had
  been processed as one image.**
  *Acceptance:* segmentation results — object count, and each object's area,
  perimeter, centroid and intensity statistics — are **identical across at least
  three different tile sizes** (e.g. 512, 1024, 4096). This is verified by a
  dedicated test suite, not incidentally.

  > This is the single hardest requirement in this document and the most common
  > failure mode in tiled WSI processing. It is stated as a user requirement,
  > not an implementation detail, because a library that gets it wrong produces
  > plausible-looking but incorrect results.

- **UR-SEG-4 (Must)** — The library shall extract object geometry as polygon
  contours in level-0 slide coordinates, including interior holes.
  *Acceptance:* an object with a known hole yields the outer contour and the
  hole as separate rings.

  > **The stored contour is the traced one** — along pixel edges, staircase and
  > all — unless UR-SEG-10's simplification is requested, which only
  > `segment.tissue_detect` offers.

- **UR-SEG-5 (Must)** — The library shall compute per-object measurements: area,
  perimeter, centroid, bounding box, per-channel intensity statistics
  (mean, standard deviation, min, max, and the integrated intensity, the sum of
  the samples over the object's level-0 pixel area), and two dimensionless shape figures,
  compactness and smoothness.
  *Acceptance:* measurements on synthetic objects of known dimensions match
  analytic values within a documented tolerance; the integrated intensity of a
  synthetic object equals the hand sum at level 0 and at a level of scale 2, and
  is tile-invariant.

- **UR-SEG-6 (Should)** — Measurements with a physical dimension shall be
  available in both pixels and calibrated physical units, using the resolution
  metadata reported by SlideIO, or the pixel size the caller sets on the workspace.
  *Acceptance:* area in um^2 equals area in px^2 scaled by the scene resolution;
  with an override, area in um^2 equals area in px^2 × the override squared;
  a scene lacking resolution metadata yields pixel units and a documented
  indication that calibration was unavailable.

- **UR-SEG-7 (Should)** — Objects shall be filterable by measurement predicates
  (e.g. minimum area) during extraction, so that discarded objects are never
  written to the store.
  *Acceptance:* extraction with a minimum-area filter on a slide with many small
  artefacts yields a materially smaller store than unfiltered extraction, and
  the filtered objects appear in no query.

- **UR-SEG-8 (Must)** — The library shall provide **separation of touching
  objects**: objects in contact within a single connected region shall be
  extractable as distinct objects, counted and measured individually rather
  than as one. Connected-component labelling (UR-SEG-2) does not satisfy this —
  it merges whatever touches.

  The **reach** of the separation decision shall be declared by the caller and
  enforced. An input requiring that decision to depend on evidence further away
  than the declared reach shall by default be **rejected with a diagnostic
  naming the operation and the distance**, and shall never be segmented
  approximately; the caller may instead declare that foreground beyond the
  reach is to be left out of every object; the result then remains invariant to
  tile size, and the run reports how much was left out.
  *Acceptance:* on synthetic touching discs of known centres and radii, object
  count, area and centroid match analytic values within a documented tolerance;
  the same input segmented at three tile sizes yields identical results, as
  UR-SEG-3 requires of every segmentation; an input whose objects lie further
  apart than the declared reach fails with that error by default rather than
  yielding a result that depends on tile size; and, where the caller has
  declared that foreground beyond the reach is left out, an input that leaves
  some out, segmented at three tile sizes, yields identical objects and
  identical counts of what was left out, unrestricted and restricted to a
  region alike (the count then being what was left out within the region).

  > The reach bound belongs in a user requirement rather than in design
  > because it is user-visible in both directions: it is a value the caller
  > sets and an error the caller receives. It is stated because separation that
  > degrades silently at tile boundaries produces a count that is *nearly*
  > right — the failure mode UR-SEG-3 exists to prevent, and the one this
  > document calls the most common in tiled WSI processing.

  > Leaving foreground out does not reopen that hazard. It is the caller's
  > declared choice, never a fallback; what is left out is the same at every
  > tile size; and the run reports how much, so a count that is nearly right
  > does not pass unnoticed. It exists because one object nobody expected —
  > a stained strand longer than the reach — otherwise fails a whole run.

  > Tile invariance is verified, not proven. The reach bounds how far each
  > pixel lies from the marker that claims it, not the flood paths that decide
  > ties between neighbouring basins, so for v1's watershed no general argument
  > shows that its halo suffices for every input, in either mode. The
  > acceptance criteria above, and the comparison of tiled runs with a
  > whole-image model (SDS `06-algorithm.md` §6.7), are the evidence; an input
  > they miss would be a defect against UR-SEG-3, not a permitted outcome.

  > This requirement states a capability, not an algorithm. Marker-controlled
  > watershed is what v1 ships for it (SDS `06-algorithm.md` §6.7); nothing
  > here obliges that choice, and a later release may satisfy it differently
  > provided the reach bound and the acceptance criteria hold.

- **UR-SEG-9 (Should)** — The library shall provide **scale-controlled region
  segmentation**: partitioning tissue into homogeneous regions whose
  granularity is governed by a single caller-supplied **scale parameter**, with
  the relative weight of spectral homogeneity against shape regularity also
  under caller control.

  The segmentation shall be **initialised from a partition rather than from
  individual pixels**, and the **seed scale shall be declared by the caller, or
  derived from the memory ceiling and reported with the result**, because it
  bounds the finest boundary the output can express. A scale parameter finer than the declared seed scale can express
  shall be **rejected with a diagnostic naming both values**, and never
  satisfied approximately.
  *Acceptance:* on synthetic mosaics whose regions are coarser than the seed
  scale, region count and per-region area match analytic values within a
  documented tolerance; the same input segmented at three tile sizes yields
  identical results, as UR-SEG-3 requires of every segmentation; increasing the
  scale parameter monotonically decreases region count; and a request finer
  than the seed scale fails with that error rather than returning a partition
  at the wrong granularity.

  > **This is a different capability from UR-SEG-1 and UR-SEG-2.** Tissue
  > detection answers *is this tissue*; connected-component labelling answers
  > *what touches what*. Neither partitions homogeneous tissue into regions at
  > a chosen scale, which is what tissue-architecture work — stroma against
  > tumour against necrosis — needs before classification, and which UR-RES-4's
  > class labels presuppose something produces.

  > **The seed-scale bound is stated here rather than left to design, for
  > UR-SEG-8's reason:** it is user-visible in both directions, a value the
  > caller sets and an error the caller receives. It exists because pixel
  > initialisation is not affordable at full resolution — the segment graph for
  > the reference slide would exceed UR-EXE-2's ceiling by three orders of
  > magnitude — so the approximation is structural rather than incidental. A
  > region segmentation that silently stops resolving detail yields a plausible
  > partition at the wrong granularity, which no downstream measurement
  > reveals.

  > **This requirement states a capability, not an algorithm.** Baatz & Schäpe
  > region merging seeded from a partition is what v1 ships for it,
  > `segment.multiresolution` (SDS `06-algorithm.md` §6.7; design
  > `superpowers/specs/2026-10-12-multiresolution-segmentation-design.md`, after
  > the assessment in `superpowers/specs/2026-10-11-multiresolution-segmentation.md`);
  > nothing here obliges that choice.

  > **No documented user need drives this** — unlike every other requirement in
  > this document, it was raised by a design assessment. It is recorded as a
  > *Should*. Until 0.21 v1 shipped nothing for it, which made it the first
  > Should here without a catalog entry; the gap was closed in the direction of
  > an operation, `segment.multiresolution` (SDS `06-algorithm.md` §6.10).
  > When the caller gives no seed scale the run derives the finest one whose
  > state fits the memory ceiling, so the same slide at another ceiling gives
  > another partition; the derived value is reported with the result
  > (`Pipeline::resolvedParameters`, SDS `05-pipeline.md` §5.5).

- **UR-SEG-10 (Should)** — Tissue regions' outlines shall be simplifiable to
  a caller-given tolerance and their holes below a caller-given area removable,
  with the simplified polygon valid, its identity unchanged and the result
  invariant to tiling. A tissue region inside a removed hole is removed with it;
  an island in a kept hole survives only if its own area is at least the minimum
  region area and its area before simplification at least the hole bound. *Acceptance:* on a staircase
  outline, tolerance 1 removes every staircase vertex not fixed; a hole one
  square pixel below the bound is removed and one at the bound kept; the
  tile-invariance tests pass with both parameters set.

- **UR-SEG-11 (Should)** — A stage shall be able to **revisit the objects of an
  earlier stage**, selected by an object query, with the pixels under them, and
  to **replace each selected object no larger than a declared size by what a
  caller-declared chain of operations segments within it**: none, one or
  several objects. The result shall be **identical at three tile sizes**, and
  each refined object shall be **linked to its source by the derived-from
  relation** (UR-RES-16).
  *Acceptance:* on a synthetic layer of clumps, single objects, pale blobs and
  one object larger than the declared size, with two selections and two
  actions (one removing, one splitting), the refined layer's objects,
  measurements and derived-from edges are identical at three tile sizes and
  equal to a reference computed on the whole image in one block; an object in no selection passes through unchanged; a
  chain that labels nothing removes the object; a split into pieces produces
  one object per piece, each with exactly one derived-from edge to its source,
  also when a piece spans a tile seam; an object larger than the declared size
  is kept, dropped or refused as declared; and the stage that does this goes
  stale when the stage it reads is re-run and keeps its objects and edges when
  the source layer is dropped (UR-STG-8, UR-STG-12).

  > **This requirement states a capability, not an algorithm.** What v1 ships
  > for it is `segment.refine_objects` evaluating a caller-declared chain of
  > catalog operations on each selected object (SDS `06-algorithm.md` §6.7;
  > design `superpowers/specs/2026-12-10-object-refinement-design.md`), with
  > the selection expressed as an object query on the stage (SDS
  > `04-workspace.md` §4.2). Nothing here obliges that choice, provided the
  > tile-invariance and derived-from criteria hold.

  > **The declared size is the price of tile invariance.** An object larger
  > than the size cannot be seen whole by every tile that holds a part of it, so
  > its refinement could differ with the tiling; it is therefore passed
  > through, left out or refused, as the caller declares, never refined
  > approximately. This is the same trade UR-SEG-8 makes with its reach bound.
  > The selection is a query on the store because every filter is a stored
  > per-object fact: every tile agrees on who is selected, whatever the tiling.
  > A merge of two objects into one is not part of this requirement; it is
  > UR-SEG-18's.

- **UR-SEG-12 (Should)** — A stage shall be able to **grow every object of a
  layer into a cell by a radius**, stopped by neighbouring objects and by a
  limit raster, with **a parent edge** from each object to its cell and
  **compartment measurements** on the cell. A pixel within the radius of
  several objects shall go to the nearest; a pixel the limit raster holds at
  zero shall go to none; an object larger than a declared size shall grow no
  cell and block its neighbours. The result shall be **identical at three tile
  sizes**.
  *Acceptance:* on a synthetic layer of nuclei, two distant nuclei each grow
  a cell of the radius; two close nuclei share the pixels between them along
  the bisector; a limit raster stops growth and leaves a nucleus outside it
  its own pixels as its cell; an oversize nucleus gets no cell, is counted and
  is never grown into; each cell holds exactly one nucleus and carries
  `nucleus.area`, `cytoplasm.area`, `nucleus.fraction` and, for each input
  plane, the means and, when asked for, the integrated intensities over its
  nucleus, its cytoplasm and the whole cell, equal to hand sums; the cells,
  measurements and parent edges are identical at three tile sizes and equal to a
  reference computed on the whole image in one block; and a restriction admits a
  cell exactly when it admits its nucleus (UR-STG-3).

  > **This requirement states a capability, not an algorithm.** What v1 ships
  > for it is `segment.expand_cells` (SDS `06-algorithm.md` §6.7; design
  > `superpowers/specs/2026-12-11-cell-detection-design.md`), reading the
  > nuclei as an anchor raster of their layer (SDS `04-workspace.md` §4.2).

  > **The declared size is, again, the price of tile invariance.** A nucleus
  > larger than the size cannot be seen whole by every tile whose cells it can
  > influence, so it grows nothing and blocks its neighbours' growth, as the
  > declared size of UR-SEG-11 does. Cells are not partitions of the tissue: a
  > cell reaches at most the radius from its nucleus.

- **UR-SEG-13 (Must)** — Contour extraction from a label raster shall let the
  caller choose what a region is: each connected set of **one equal value**, so
  that touching regions of different values are different objects, or each
  connected set of **pixels that are not background**, so that they are one. With
  regions of one value, the caller shall be able to store that value on each
  object as a named measurement. A stage recorded before the choice existed shall
  keep the first meaning.
  *Acceptance:* two touching regions of different values are two objects under
  the first choice and one under the second, whole and across tile seams; the
  stored value equals the region's label exactly; a recorded parameter set
  without the choice replays unchanged (`tests/algorithm/test_contours.cpp`).

- **UR-SEG-14 (Must)** — A stage shall be able to **measure intensity under the
  objects of another layer**, whoever wrote them, in the planes its own chain
  computes, and to attach the results to those objects without changing the
  layer: the mean, standard deviation, minimum, maximum and, when asked for, the
  integrated intensity (UR-SEG-5) of each plane over the object's pixels, under
  names a caller-given prefix keeps apart. The caller declares the largest
  object size. An object seen to continue beyond what its tile can see shall be
  counted and not measured. Geometric measurements shall be refused.
  *Acceptance:* the figures equal a per-object double-precision reference and
  are the same at different tile sizes; an object larger than the declared size
  is skipped and counted; objects imported from a label mask are measured in a
  stain plane (`tests/algorithm/test_measure_intensity.cpp`,
  `tests/workspace/test_measure_stage.cpp`).

  > **Limit: the declared size must cover the largest object.** An object with
  > parts farther apart than the declared size, or whose pixels at the edge of
  > the visible area lie under another object with a smaller identifier, is
  > measured over the pixels that are visible and is not counted as truncated,
  > because the raster of the layer does not show that it continues. Its figures
  > then describe a part of the object. When a later operation of the same chain
  > has a halo, two tiles can find different figures for such an object, and the
  > stage fails instead of storing either. The design asked for every oversize
  > object to be skipped (§6.6 there); the operation has no access to the
  > object's geometry, so it cannot detect these cases.

- **UR-SEG-15 (Must)** — The library shall find the **local maxima** of a plane
  above a caller-given floor and store each as a one-pixel object: a pixel is a
  maximum when no other pixel within a caller-given distance is higher, and of
  equal ones the topmost, then leftmost, is taken. The maxima shall not depend on
  how the slide is divided into tiles, and a restricted run shall find exactly
  the unrestricted run's maxima that lie inside the restriction. When asked for,
  each object shall carry the value of every input plane at its pixel.
  *Acceptance:* the maxima equal the rule evaluated per pixel over the whole
  level; a plateau gives one object, a value equal to the floor none, and NaN
  neither wins nor suppresses; the objects are identical at three tile sizes; a
  restricted run gives the unrestricted maxima inside it; and over a blob
  response (UR-PIX-13) an object carries the response and its scale
  (`tests/algorithm/test_local_maxima.cpp`).

- **UR-SEG-16 (Should)** — The growth of objects into cells (UR-SEG-12) shall be
  able to run **by propagation over an intensity plane**: a pixel goes to the
  object with the cheapest path to it, where a step costs its length and more
  across an intensity change, by a caller-given weight, except where a ceiling
  (below) hides the change, and never less than its length. A step out of an object
  shall cost its length alone, whatever the object's own intensity. The caller shall
  be able to give a ceiling, above which a sample counts as the ceiling in a step's
  cost and only there; without one every sample counts as it is. A path shall cost at
  most the radius and shall not enter what the limit raster blocks. The compartment measurements, the parent edge and the treatment
  of objects larger than the declared size shall be those of UR-SEG-12, and the
  result shall be **identical at three tile sizes**. Growth by distance shall stay
  the default and unchanged.
  *Acceptance:* two nuclei with a dim line between them, off the bisector, meet at
  the line and not at the bisector; a cell reaches behind a wall in the limit
  raster only through its gap and only within the radius; at weight 0 a nucleus
  on a flat plane grows the octagon of the eight-neighbour path length; a nucleus
  whose own samples lie far above a flat plane around it grows that cell at any
  weight; with a caller-given ceiling at the plane's value, above which a sample
  counts as the ceiling in the cost, so does one whose stain falls off gradually
  outside its outline; and the cells and their measurements are identical at three
  tile sizes on a textured plane (`tests/algorithm/test_expand_cells.cpp`).

  > **The weight does not stop a cell at the cytoplasm's edge.** It decides the
  > border between neighbouring cells. Where a cell ends is set by the radius and
  > by the limit raster, for example a cytoplasm mask.

- **UR-SEG-17 (Should)** — The growth of objects into cells (UR-SEG-12, UR-SEG-16)
  shall be able to measure a **membrane** as a third compartment: a band of a
  caller-given width inside the cell's boundary, outside the nucleus. The cytoplasm
  shall then be the rest of the cell, and the membrane shall be measured as the other
  compartments are. Every boundary shall count, whether a neighbouring cell, the
  radius, the limit raster or the level's edge made it. Given a threshold and one of
  the input planes, a cell shall also carry the **completeness** of its membrane: of 36
  equal angular sectors around the centroid of the nucleus, the share whose mean of
  that plane over the band is at or above the threshold, counted over the sectors that
  hold a band pixel with a sample. A mean and the completeness shall be absent, not
  zero, without a sample, and the completeness also without a threshold. The result
  shall be **identical at three tile sizes**. Without a width nothing shall change.
  *Acceptance:* at width 1 the band is the cell's outline, the pixels outside the
  nucleus with an outside pixel among their 8 neighbours; at width 3 it equals a
  brute-force band; the numbers of the nucleus and of the whole cell are the same with
  and without a width; a ring stained on one half has a completeness of about one half;
  a cell cut by the limit raster has membrane along the cut and is judged there;
  sectors the nucleus fills to the boundary are not counted; the completeness is absent
  without a threshold, without a sample, and in a cell that holds no pixel of its
  nucleus; and the cells and their measurements are identical at three tile sizes in
  both growth modes (`tests/algorithm/test_expand_cells.cpp`).

  > **The band is not a detected membrane.** It lies inside the boundary that growth
  > produced. A cell whose real membrane lies elsewhere is measured where its boundary
  > is.

- **UR-SEG-18 (Should)** — The revisiting of stored objects (UR-SEG-11) shall be able
  to **merge** the objects a query selects: those that touch, or whose gap is at most a
  declared distance, shall be joined, transitively, into a group, and the group shall
  either become **one object** or be **segmented again** by the caller's chain, which
  sees the whole group instead of its fragments. An object the query does not select
  shall never join a group. Objects joined across a gap shall be connected by a bridge
  of background pixels, and nothing else shall be filled. A caller shall be able to
  refuse a join across pale background by a least intensity along the gap. A group
  wider or higher than the declared size is treated as an oversize object is. The run
  shall report how many objects were merged away. The result shall be **identical at
  three tile sizes**, and every result shall be **linked to every source object** by the
  derived-from relation (UR-RES-16). Without a merge distance nothing shall change.
  *Acceptance:* objects sharing a pixel side merge at distance 0; a corner contact and
  one straight background pixel merge at distance 1 and not at 0; one diagonal
  background pixel is a gap of 3; an unselected or third object on the path keeps two
  objects apart; two discs three pixels apart become one connected object with a bridge
  and no other filling; the intensity criterion keeps a dark gap open and closes a
  bright one; merging touching discs and splitting them again by a watershed gives the
  discs, each with one edge to the object it shares pixels with; a merged object carries
  an edge to every member; each oversize policy applies to a group whose members each
  fit; the merged count is the members minus the groups; and objects, edges and the
  removed, kept-whole and merged counts are identical at three tile sizes, also with the
  raw layer segmented at a finer level, and so is the oversize count except for the
  limit with a finer raw layer that SDS `06-algorithm.md` §6.7 names
  (`tests/algorithm/test_refine_merge.cpp`, `test_refine_objects.cpp`:
  `RefineMerge.GapCountsFourConnectedBackground`, `RefineMerge.PathVerdicts`,
  `RefineMerge.ContinuityUsesTheShoulders`, `RefineMerge.BridgeIsPathPlusRestrictedLens`,
  `RefineObjects.MergeTouchingEmitsOneObjectWithEveryEdge`,
  `RefineObjects.UnifyWithinDistanceBridgesTheGap`, `RefineObjects.CornerContactIsGapOne`,
  `RefineObjects.UnselectedNeighbourNeverJoins`, `RefineObjects.ContinuityKeepsADarkGapApart`,
  `RefineObjects.MergeThenSplitRedrawsTheClump`, `RefineObjects.GroupOversizePolicies`,
  `RefineObjects.MergedCountIsMembersMinusGroups`,
  `RefineObjects.MergeTilingInvariantAtThreeSizes`,
  `RefineObjects.MergeAndSplitTilingInvariantAtThreeSizes`,
  `RefineObjects.MergeWithContinuityTilingInvariantAtThreeSizes`,
  `RefineObjects.MergeTilingInvariantWhenRawLayerIsFiner`; `tests/workspace/test_refine_stage.cpp`:
  `WorkspaceRefine.MergingStageLinksEveryMemberAndStoresTheCount`; `tests/run/test_slide_run.cpp`:
  `SlideRun.ReportsMergedObjectsPerStage`).

  > **The gap is counted in background pixels**, along a path of horizontal and
  > vertical steps. A diagonal gap of one pixel is a gap of 3, not 1.

  > **This requirement states a capability, not an algorithm.** What v1 ships for it is
  > the `mergeDistancePx` key of an action of `segment.refine_objects` (SDS
  > `06-algorithm.md` §6.7). Merging per parent region and absorbing objects of a second
  > selection are not part of it (§6.10).

- **UR-SEG-19 (Should)** — A stage shall be able to **measure texture under the objects
  of another layer** (UR-SEG-14's mechanism): per plane of its chain and per object, the
  Haralick co-occurrence statistics at chosen offset distances with the four directions
  averaged, the rotation-invariant uniform local-binary-pattern histogram, the grey-level
  entropy and the mean local standard deviation, counting only pixel pairs,
  neighbourhoods and windows that lie wholly inside the object, so the figures do not
  depend on the tiling. Grey levels shall be quantised per object over its own range
  unless the caller gives a fixed range.
  *Acceptance:* the figures equal a per-object double-precision brute-force reference and
  are the same at three tile sizes; analytic values of a checkerboard, a uniform object
  and a two-tone edge; a half-contrast copy scores the same under per-object quantisation
  and differently under a fixed range (`tests/algorithm/test_measure_texture.cpp`,
  `tests/workspace/test_measure_stage.cpp`).

- **UR-SEG-20 (Should)** — A stage shall be able to compute **texture planes**: the Haralick
  co-occurrence statistics, the local-binary-pattern histogram, the grey-level entropy and
  the local standard deviation of the square window around every pixel of the analysis
  level, one plane per figure. The planes shall not depend on the tiling. Grey levels shall
  be quantised over one fixed range, the same for every window. A compact set of planes
  shall be the default and the full set selectable, in a documented order, and the planes
  shall be stored as an ordinary raster that a later stage can read.
  *Acceptance:* every plane equals a per-pixel double-precision brute-force reference, the
  level's edge and NaN samples included; the planes are the same bit for bit at three tile
  sizes; the local standard deviation of a flat window is exactly 0, and an extreme sample
  outside a window does not change it; the planes agree with UR-SEG-19's figures on a square
  object of the window's side without NaN samples, under the same parameters; a stage stores
  the default planes and they are read back (`tests/algorithm/test_pixel_texture.cpp`,
  `tests/workspace/test_measure_stage.cpp`).

- **UR-SEG-21 (Should)** — A stage shall be able to **count spots under the objects of
  another layer** (UR-SEG-14's mechanism): per plane of its chain and per object, the number
  of local maxima of the plane's blob response (UR-PIX-13, UR-SEG-15) on the object's pixels,
  the sum and the mean of the plane's samples at them, and the ratio of the counts of each
  pair of planes the caller names. A spot shall belong to the one object that holds its
  pixel, and the figures shall not depend on the tiling. An object without a spot shall get
  the count 0, and an object that cannot be seen whole shall get no figure and be counted as
  truncated.
  *Acceptance:* dots of known position and height give exact counts, sums, means and ratios;
  on a random scene, in `Float32`, `Float64` and `UInt8`, the spots are the one-pixel objects
  that `pixel.blob_response` and `segment.local_maxima` make with the same parameters, by the
  object at their pixel (`MeasureSpots.AgreesWithTheSeedingChain`,
  `MeasureSpots.AgreesWithTheSeedingChainOnTies`); every figure is the same bit for bit at
  three tile sizes (`MeasureSpots.InvariantAtThreeTileSizes`); an object beyond the declared
  size records nothing and is counted (`MeasureSpots.ATruncatedObjectRecordsNothing`,
  `MeasureSpots.AnObjectLeavingTheInnerRectIsTruncated`); a stage stores the counts of dots
  in segmented nuclei (`SpotsStage.CountsAreStoredOnTheLayer`)
  (`tests/algorithm/test_measure_spots.cpp`, `tests/workspace/test_measure_stage.cpp`).

  > **A spot is one pixel.** Dots closer together than the distance the caller gives count
  > once; the size of a dot and the number of dots in a cluster are not estimated.

## 9. Results, storage and interoperability

Objects are held in a persistent store and read through streaming queries. No
requirement in this document may be satisfied by an API that returns all
objects of a stage at once.

- **UR-RES-1 (Must)** — Objects shall be written to a persistent,
  spatially-indexed object store as they are produced, so that peak memory is
  independent of the number of objects.
  *Acceptance:* a stage producing the reference object count (10 million)
  completes within the configured memory ceiling (UR-EXE-2).

- **UR-RES-2 (Must)** — Objects shall be readable through a **cursor** over a
  query, iterating in bounded memory regardless of how many objects match.
  *Acceptance:* iterating all 10 million objects of a stage keeps measured peak
  RSS within the configured ceiling.

- **UR-RES-3 (Must)** — The store shall support **spatial queries** — retrieving
  objects intersecting or contained by a given rectangle or polygon — without a
  full scan.
  *Acceptance:* querying a small region of a 10-million-object stage returns in
  time proportional to the result size, not to the store size; a full scan of
  the same store is measurably slower by orders of magnitude.

- **UR-RES-4 (Must)** — Each object shall carry: a stable identifier, geometry
  as a polygon contour (including interior holes) in level-0 slide coordinates,
  a bounding box, the layer it belongs to, the identifier of the stage that
  produced it, its measurements, and an **optional** class label drawn from the
  store's vocabulary (UR-RES-17). An object with no label is **unlabelled** — a
  valid state in any layer, not an inconsistency — and the unlabelled objects of
  a layer shall be queryable.
  **The parent relation shall not be a property of the object** — it is held as
  a separate edge record (UR-RES-5), so that an object can be attached after it
  was written without rewriting it.

- **UR-RES-5 (Must)** — The store shall hold **parent edges** as first-class
  records of the form *(child, parent, asserting stage)*. Any stage may assert
  an edge between an object and an object in a lower layer (UR-RES-14),
  irrespective of which stage created either endpoint and of the order in which
  the two were created; asserting an edge shall not modify either object. The
  store shall support querying the children of a given object and the parent of
  a given object. An object with no parent edge is **unattached** — a valid
  state, not an inconsistency — and the unattached objects of a layer shall be
  queryable.
  *Acceptance:* a `nuclei` stage run before any cell exists writes unattached
  nuclei, and a later `cells` stage creates cells and asserts the
  nucleus-to-cell edges without rewriting the nuclei; a three-stage
  tissue/cell/nucleus run yields nuclei reachable from their tissue region by
  traversing two edges, in either execution order.

- **UR-RES-6 (Should)** — Materialising query results into memory shall be
  available as an explicit, separate call that operates on a filtered query, and
  shall be documented as bounded by the caller's filter.
  *Acceptance:* the API offers no call that materialises an unfiltered stage.

- **UR-RES-7 (Must)** — Label and probability maps shall be obtainable as a
  multi-resolution raster: either as a pipeline scene readable at any level, or
  written to a pyramidal TIFF.
  *Acceptance:* a written mask reopens in SlideIO with the expected levels and
  dimensions.

- **UR-RES-8 (Must)** — The library shall import and export object geometry and
  properties as GeoJSON, interoperable with QuPath. Export shall stream, and
  shall accept a query so that a subset can be exported without materialising
  the whole stage.
  *Acceptance:* objects exported from this library open in QuPath with geometry
  and measurements intact; a QuPath-exported annotation file imports and is
  usable as a processing ROI; exporting 10 million objects stays within the
  memory ceiling.

- **UR-RES-9 (Must)** — Object measurements shall be exportable as a table, one
  row per object, in CSV, driven by the same query mechanism as UR-RES-2.
  *Acceptance:* the file loads in pandas with the documented column schema.

- **UR-RES-10 (Should)** — Tabular export shall additionally support at least
  one binary columnar format (e.g. Parquet) for result sets impractical to
  handle as CSV.

- **UR-RES-11 (Must)** — The store shall carry provenance: source slide
  identifier, scene index, library version, and, per stage, the pipeline
  configuration that produced its objects.
  *Acceptance:* provenance is recoverable from the store alone, without the
  code that produced it, and is included in GeoJSON and tabular exports.

- **UR-RES-12 (Must)** — The store format shall be documented and versioned, and
  the library shall refuse to open a store written by an incompatible version
  with a clear diagnostic rather than misreading it.
  *Acceptance:* opening a store with a bumped incompatible version number fails
  with a message naming both versions.

- **UR-RES-13 (Must)** — Each object shall record the **layer** it belongs to, as
  a property of the object itself and independently of the stage that produced
  it, so that objects arriving without a stage still have a layer.
  *Acceptance:* a GeoJSON import places its objects in a named layer, and
  querying that layer returns them alongside objects written by a stage.
- **UR-RES-14 (Must)** — A parent edge (UR-RES-5) shall connect two objects in
  **semantic layers**, the parent in a **lower layer** than the child though not
  necessarily the immediately adjacent one. The store shall reject an edge whose
  parent is in the same or a higher layer, and shall reject an edge with either
  endpoint in a primitive layer, since a primitive layer has no position in the
  hierarchy. An object with no parent edge is unattached, which is valid at any
  layer.
  *Acceptance:* attaching a nucleus directly to a tissue region succeeds when
  the `cells` layer is skipped; attaching a cell to another cell, to a nucleus,
  or to a superpixel fails with a diagnostic naming both layers.

- **UR-RES-15 (Should)** — The layer shall accompany objects in GeoJSON and
  tabular exports, so that a hierarchy round-trips through interchange rather
  than surviving only inside the store.
  *Acceptance:* objects exported and re-imported land in the same layers, with
  parent relations intact.

- **UR-RES-16 (Must)** — The store shall hold a **derived-from** relation,
  distinct from parent edges, linking an object to the primitive objects it was
  built from. It shall be **many-to-many** — one primitive may contribute to
  several objects, and one object may be built from many primitives — optional,
  queryable in both directions, and **valid when empty**, so that dropping a
  primitive layer leaves the objects derived from it intact rather than
  dangling.
  *Acceptance:* a tissue region merged from superpixels reports the superpixels
  it was built from, and a superpixel straddling two tissue regions reports
  both; after the primitive layer is dropped the tissue regions remain complete
  and queryable, reporting no origins.

- **UR-RES-17 (Must)** — The library shall ship a **standard class-label
  vocabulary**: documented, versioned independently of the store format, and
  stable within a major version. Each store shall record the vocabulary version
  it was written against, and each label shall record whether it is standard or
  workspace-local. A store written against a newer vocabulary than the reading
  library knows shall report its unrecognised labels as such, with identifier
  and string intact, rather than dropping or renaming them. The per-object cost
  of a class label shall not scale with the length of the label string. The
  vocabulary shall be **global to the store**: one set of labels shared by every
  layer, semantic and primitive alike, never scoped or subsetted per layer.
  *Acceptance:* a store reports its vocabulary version; a label introduced in a
  later release is readable by an earlier library as an unrecognised standard
  label; doubling the length of every label string leaves store size
  substantially unchanged.

- **UR-RES-18 (Must)** — A workspace shall be able to **add class labels of its
  own** at any time — without modifying the library, without re-running
  completed stages, and without a store-format migration. Workspace-local labels
  shall be usable, queryable and exportable exactly as standard ones are, and
  shall be marked as local wherever a label is reported — in the store, in
  GeoJSON and in tabular exports — so that a consumer can tell which labels are
  portable between workspaces and which are not.
  *Acceptance:* a label added after the `nuclei` stage has completed is applied
  by a later stage and appears in exports flagged as workspace-local, with the
  previously written nuclei unchanged.

- **UR-RES-19 (Must)** — On import (UR-RES-8), a label belonging to neither the
  standard nor the workspace vocabulary shall be handled by a declared policy:
  **strict**, rejecting the import with a diagnostic naming the label, or
  **permissive**, registering it as a workspace-local label and recording that
  it arrived by import rather than by declaration. The policy in force and the
  outcome shall both be recoverable from the store.
  *Acceptance:* importing a QuPath annotation classified `my-weird-class` fails
  under strict with the label named, and under permissive adds it as
  workspace-local, marked as import-registered.

- **UR-RES-20 (Must)** — The import of a GeoJSON file (UR-RES-8) shall be
  available **as a stage**: it writes one layer, depends on nothing in the
  workspace, is recorded, re-run, cancelled and discarded as any other stage
  is, and can be read by later stages. The label policy (UR-RES-19) is the
  stage's own, strict unless declared otherwise. A file that is missing,
  cannot be opened or parsed, or names a label a strict stage does not accept,
  shall be refused before the objects of an earlier import are discarded. A
  cancellation before the run starts shall leave the stage's status and
  objects as they were. The numbers of objects imported, labels registered and
  features skipped shall be recorded with the stage.
  *Acceptance:* the imported objects land in the layer as the stage's; a
  re-run replaces them; an unknown label is refused by a strict stage before
  any discard, with the stage, the file and the label named, and is registered
  by a permissive one; an import cancelled or failed after it starts leaves no
  object; a refused file leaves the stage's status and its earlier objects as
  they were (`tests/workspace/test_import_stage.cpp`).

  > A label a permissive import registered stays in the vocabulary when the
  > import then fails or is cancelled. The provenance the file itself carries is
  > not stored; the stage's record names the path.

- **UR-RES-21 (Must)** — The import of a **label mask**, an image whose pixel
  values identify regions with 0 as background, shall be available as a stage on
  the terms of UR-RES-20. Each connected region of one value becomes one object,
  whatever the tile size, carrying that value as a measurement, and carrying a
  class label where the stage maps the value to one. The mask shall have one
  channel of integers and exactly the size of one level of the slide; any other
  mask shall be refused before anything is written. The import shall decode no
  pixel of the slide.
  *Acceptance:* the regions of masks of 8, 16 and 32 bits become objects with
  their values; a region across several tiles is one object, identical at two
  tile sizes; mapped values carry their label and others none; a mask that fits
  no level is refused naming the levels' sizes; a mask at level 1 gives objects
  in level-0 coordinates (`tests/workspace/test_import_stage.cpp`).

  > **Limit: sample types.** SlideIO opens no TIFF of `UInt32` or 64-bit
  > integers, so such a mask is refused. `Byte`, `Int8`, `UInt16`, `Int16` and
  > `Int32` masks work. A TIFF that lacks the `SamplesPerPixel` tag is read as
  > one channel, the TIFF default, from SlideIO 7c8be4d on.

- **UR-RES-22 (Must)** — The library shall **summarise a selection of objects in
  one query**: count, sum, mean, standard deviation, minimum, maximum,
  percentiles, a histogram, density and area fraction of a named measurement,
  grouped by the producer's label, by the labels a stage asserted, by parent, or
  by the regions of a layer whose outline holds the object's anchor pixel, with
  the group's area from its geometry. The value of an object is its producer's
  measurement, else the most recently completed visible stage's assertion, or
  the value one named stage asserted.
  *Acceptance:* every statistic against hand values on a store of known objects,
  percentiles on odd and even counts, histogram edges half-open; each grouping,
  an object with two labels of one stage counted in both, an unlabelled one
  ungrouped; nested regions each count a cell and a cell on a shared edge is
  counted once; density and area fraction with and without a pixel size; every
  refusal; a million objects summarised within the time SDS `03-storage.md` §3.13
  documents (`tests/storage/test_aggregate_query.cpp`,
  `tests/workspace/test_workspace.cpp`).

## 9a. Observation

Two processes run concurrently against one workspace. A **script** process —
typically Python — runs a stage and writes objects. A **viewer** process
displays the slide and overlays results, reacting as layers are declared and
objects are produced, querying their geometry to draw them.

The viewer may start before, during or after the script; may be closed and
reopened; may run alongside other observers; and must not slow the script down
or be able to corrupt what it writes.

- **UR-OBS-1 (Must)** — A store being written by one process shall be readable
  concurrently by other processes. Readers shall neither block the writer nor
  be blocked by it, and shall observe a consistent snapshot rather than a
  partially applied transaction. Concurrent *writers* remain out of scope.
  *Acceptance:* while a stage writes the reference object count, a second
  process issues spatial queries continuously throughout and observes no error,
  no partially written batch, and no measurable reduction in writer throughput.

- **UR-OBS-2 (Must)** — The store shall hold an **event journal**: append-only,
  monotonically sequenced, and readable by any process that can read the store.
  Each event shall be written **in the same transaction as the data it
  describes**, so that an event and its data commit or fail together.
  *Acceptance:* a test asserts that no committed object batch lacks its event
  and no event references objects absent from the store, including after the
  writer process is killed at randomised points during a stage.

  > Stated as atomicity rather than as a delivery guarantee because this is the
  > property that makes the journal usable as a source of truth. A notification
  > sent separately from the write it announces can be lost, duplicated or
  > reordered relative to the data; one committed with it cannot.

- **UR-OBS-3 (Must)** — Events shall be readable through a forward-only
  **cursor** keyed on sequence number, in bounded memory. A subscriber shall be
  able to begin at any sequence, including the beginning of the journal or its
  current end, and shall be able to persist its position and resume from it in
  a later process.
  *Acceptance:* a subscriber started after N batches have been written replays
  all N in order; a subscriber stopped and restarted from its persisted
  position resumes with no gap and no duplicate; three independent subscribers
  at different positions each observe the complete sequence from their own
  starting point.

- **UR-OBS-4 (Must)** — Objects shall become visible to observers at
  **batch-commit granularity** while the producing stage is still running.
  Queries shall by default return only objects of completed stages, so that
  UR-STG-5 holds unchanged for later stages; an observer shall opt in
  explicitly to objects of in-flight stages. When a stage fails, is cancelled,
  or is re-run, the journal shall record a discard event, and the objects that
  stage wrote shall cease to be returned by any query.
  *Acceptance:* an observer sees objects appear during a running stage; a later
  stage querying the same layer while that stage runs sees none of them;
  killing the stage produces a discard event, after which the objects are
  returned by no query, with or without the opt-in.

- **UR-OBS-5 (Must)** — The journal shall record at least: **layer declared**,
  **objects added**, **edges asserted**, **label added**, **stage state
  changed**, **stage discarded**, and **primitive layer dropped**. An
  objects-added event shall carry the layer, the producing stage, the object
  count and the union bounding box of the batch, so that an observer can decide
  whether the batch is relevant before querying its geometry. Events shall not
  carry object geometry.
  *Acceptance:* each event kind is emitted and observed in a test; an observer
  whose viewport does not intersect a batch's bounding box issues no query for
  it; journal size for the reference object count is a documented and measured
  fraction of store size.

- **UR-OBS-6 (Must)** — Any mechanism used to notify a subscriber that new
  events exist shall be **local to the machine** and scoped by operating-system
  permissions. The library shall open no network socket. **Correctness shall
  not depend on that mechanism**: a subscriber that only polls the journal
  shall observe every event, in order, with no loss.
  *Acceptance:* no listening network socket exists in either process during a
  subscribed run, verified by inspection; with the notification mechanism
  disabled by configuration, a polling subscriber observes an event sequence
  identical to one observed with it enabled.

  > Whole-slide images routinely carry patient identifiers in their metadata.
  > A library that opens a localhost listener as a side effect of subscribing
  > to events creates an exposure that costs nothing to avoid, and one that a
  > downstream integrator handling identifiable data under the HIPAA Security
  > Rule or GDPR would have to assess and document. Keeping the channel to a
  > named semaphore or Unix domain socket keeps it inside the machine's own
  > permission model.

- **UR-OBS-7 (Should)** — The journal shall have a documented retention policy,
  and the store shall support truncating it below a recorded watermark without
  affecting objects, edges or stage state. A subscriber whose position has been
  truncated away shall be told so explicitly rather than silently resuming from
  a later point.
  *Acceptance:* truncating the journal of a store holding the reference object
  count leaves every query result unchanged; a subscriber resuming from a
  truncated position receives a documented error naming its position and the
  oldest retained sequence.

## 9b. Classification and scoring

- **UR-CLS-1 (Must)** — The library shall **classify the objects of a layer by a
  measurement**: ascending cut-offs and one class per bin, asserting the class as
  a label and the bin index as a measurement, reading the producer's value or the
  value a named stage asserted, with a declared handling of objects that lack it.
  *Acceptance:* nine objects of known values land in the bins the cut-offs say, a
  value on a cut-off in the upper bin; a missing value is skipped and counted or
  takes the named class; an undeclared source is refused before the run; a refused
  run registers no label (`tests/workspace/test_object_stage.cpp`).

- **UR-CLS-2 (Must)** — The library shall **score the regions of a layer from the
  classes asserted on a cell layer**: for each region, the cells whose anchor
  pixel its outline holds are counted per class, and the classified,
  unclassified and positive cell counts, the positive fraction, the H-score and
  the Allred score are stored on the region as measurements of the scoring
  stage, which goes stale with the cell layer, the classifier and the
  parameters; the same figures are available for any selection of cells in one
  call.
  *Acceptance:* five regions of known cells, one nested, one with a hole, each
  figure against hand values including H-score 0, 300 and a fractional one; the
  Allred table's boundaries at 1/100, 1/10, 1/3 and 2/3 and the rounding
  of the intensity score; a minimum cell count withholds the scores; a bin count
  disagreeing with the classifier is refused before the run; staleness when the
  classifier re-runs; the summary of the whole layer equals a whole-slide
  region's figures (`tests/workspace/test_object_score.cpp`,
  `tests/reporting/test_scores.cpp`).

## 9c. Spatial relations

- **UR-SPA-1 (Must)** — The library shall **measure the neighbourhood of the objects
  of a layer**: for each selected object, the number of objects within a radius of
  it, the distance between two objects being the smallest distance between their
  outlines and 0 when they touch or overlap; the number that touch it; and, when
  there is one, the edge distance and the centroid distance to the nearest, stored on
  the object as measurements in pixels, and in micrometres when the pixel size is
  known. The objects counted are those of the selected layer or of another declared
  layer, and can be restricted to one class that a named classifying stage asserted.
  The figures go stale with the objects, the classifier and the parameters.
  *Acceptance:* hand-laid objects at known distances give the counts, the touching
  counts and both distances, an object exactly at the radius counted and an object
  never counting itself; the distance is 0 for shared edges and vertices, containment
  and crossing, and reaches to the edge of a hole; micrometre twins with a pixel size
  and none without; a class counts only the objects the named stage put in it; an
  undeclared layer or classifier and an unknown class are refused before the run;
  staleness when the classifier re-runs; random objects give the figures of an
  all-pairs computation; the figures are identical at two tile sizes
  (`tests/workspace/test_object_neighbours.cpp`,
  `tests/workspace/test_polygon_distance.cpp`).

- **UR-SPA-2 (Must)** — The library shall **relate the objects of a layer to the regions
  of another**: for each selected object, whether a region holds its anchor pixel; a
  parent edge (UR-RES-5) to that region, unless the caller switches it off or the object
  already has a parent, which is kept; and the signed distances from the object's outline
  and from its centroid to a region boundary, positive inside and negative outside, stored
  on the object as measurements in pixels, and in micrometres when the pixel size is
  known. The boundary is that of the holding region, or else of the nearest one. The
  regions that count can be restricted by their own label or to one class that a named
  classifying stage asserted, and the distances by a largest distance. The figures and
  edges go stale with the objects, the regions, the classifier and the parameters.
  *Acceptance:* hand-laid regions and objects give `inside`, both distances and the parent,
  a hole counting as outside; a distance exactly at the limit is kept; an existing parent
  survives; each class filter counts only its regions; an undeclared regions layer or
  classifier and, with a parent to assign, a layer that is no ancestor are refused before
  the run; a re-run after the regions change replaces the edges;
  random regions give the figures of an all-pairs computation; the figures are identical
  at two tile sizes (`tests/workspace/test_object_relate.cpp`,
  `tests/workspace/test_region_index.cpp`).

- **UR-SPA-3 (Must)** — The library shall **bin the objects of a selection into a coarse
  grid and write it as a raster**: for each cell of a chosen size in micrometres or level-0
  pixels, aligned to the scene origin, the number of selected objects whose anchor pixel it
  holds, that number per square millimetre, or the sum or mean of one measurement over them,
  as a Float64 raster one stage writes and any later stage reads back; a cell without objects
  holds 0, or NaN for a mean; a grid above the workspace's memory ceiling is refused before
  the run.
  *Acceptance:* hand-laid objects give the counts, densities, sums and means cell by cell,
  including the last partial cell and an anchor on a cell's first and last pixel; the
  statistics without a pixel size, an asserted measurement without `dependsOn` and a grid
  above the ceiling are refused before the run; a later pixel stage reads each cell's value
  over its footprint and goes stale when the grid is rewritten; a failed run leaves no
  raster; the raster's overviews skip NaN (`tests/workspace/test_object_density.cpp`,
  `tests/workspace/test_object_stage.cpp`, `tests/storage/test_pyramid_tiff_writer.cpp`).

- **UR-SPA-4 (Must)** — The library shall **compare the objects of a layer with those of
  another**: for each selected object, the number of objects of the other layer that
  overlap it, the intersection over union with the best match, the share of the object that
  the best match holds, and the share that all of them cover together, stored on the object
  as dimensionless measurements, 0 when nothing overlaps it. Intersections and areas are
  counts of the level-0 pixels whose centre lies inside the outlines. The best match can be
  required to reach a smallest intersection over union, and can become the object's parent
  (UR-RES-5) when the caller asks for it and the object has none. The objects that count can
  be restricted by their own label or to one class that a named classifying stage asserted.
  The figures and edges go stale with both layers, the classifier and the parameters. It is
  the object rule `object.overlap`.
  *Acceptance:* hand-laid objects give the four figures for identical, half-overlapping,
  nested and several overlapping objects, and zeros for touching objects, an object in a
  hole and no object at all; a polygon with a diagonal edge has an intersection over union
  of 1 with its copy, and two that share only the diagonal do not overlap; an intersection
  over union of exactly the smallest one counts; an existing parent survives; each class
  filter counts only its objects; the selection's own layer, an undeclared layer or
  classifier and, with a parent to assign, a layer that is no ancestor are refused before
  the run; staleness when the other layer is produced again; a large region that many
  objects meet is scanned once; the pixels of random polygons are those of a point test
  (`tests/workspace/test_object_overlap.cpp`, `tests/workspace/test_pixel_runs.cpp`).

## 10. Multi-stage processing and workspaces

Analysis proceeds as a sequence of named stages — for example background
extraction, then nucleus extraction, then cell extraction — which may run hours
or days apart, in separate processes. Results must therefore be durable and
resumable, not held in a running process.

**Layers and stages are different things.** A stage is a unit of *work* — named,
stateful, re-runnable. A layer is a unit of *meaning* — what the objects are and
what contains them. The common case is one stage producing one layer, which is
why the two are easy to conflate. They come apart when a single stage emits two
layers in one pass (cells and their nuclei), when one layer is filled by several
stages (tissue regions from a background stage plus imported manual
annotations), or when a layer arrives with no stage at all (GeoJSON imported
from QuPath). An object therefore records its layer as well as the stage that
produced it (UR-RES-13).

**The layer ordering is structural, not temporal.** It constrains what contains
what; it never constrains what runs when. Execution order is carried solely by
declared stage dependencies (UR-STG-2). A pipeline may segment nuclei first and
build cells around them afterwards — the nucleus still occupies a layer above
the cell, and the `cells` stage asserts the parent edges when it runs
(UR-RES-5). Nothing requires a containing object to exist before the objects it
will contain.

- **UR-STG-1 (Must)** — The library shall provide a **workspace**: a durable
  artifact binding a slide to its object store and the recorded state of every
  stage, openable across processes and machine restarts.
  *Acceptance:* a workspace written by one process is opened by a second process
  after the first has exited, with all objects and stage states intact.

- **UR-STG-2 (Must)** — Stages shall be named, shall declare the earlier stages
  they depend on, and shall be executable individually.
  *Acceptance:* running the `cells` stage on a workspace whose `nuclei` stage is
  complete consumes the existing nuclei without recomputing them.

- **UR-STG-3 (Must)** — A stage shall be able to read the objects of any
  completed earlier stage, including by spatial query, and to assert parent
  edges involving them, whether those earlier objects are the parents or the
  children of the objects it writes (UR-RES-5).
  *Acceptance:* a `cells` stage restricted to regions from a `background` stage
  produces no objects outside those regions, and a stage run at level 0 and
  restricted to a layer written at level 0 admits exactly the objects whose anchor
  pixel the layer's objects cover under the fill rule (for outlines along pixel
  lines, exactly the anchors inside them); an object stage attaches stored objects to
  regions written by an earlier stage (`tests/workspace/test_object_relate.cpp`).

- **UR-STG-4 (Must)** — Each stage shall record its state — at minimum
  `pending`, `running`, `complete`, `failed` — together with its configuration
  and completion time, and this state shall be queryable without running
  anything.
  *Acceptance:* a workspace can be inspected to report which stages are done and
  what configuration produced each.

- **UR-STG-5 (Must)** — The workspace shall be durable at **stage boundaries**:
  a completed stage's objects survive process termination, and a stage
  interrupted before completion shall leave the workspace in its prior
  consistent state, with no partial objects visible to later stages.
  *Acceptance:* killing the process mid-stage and reopening the workspace shows
  the interrupted stage as not complete and exposes none of its objects; the
  preceding stage is intact.

  > An **observer** is not a later stage. Objects of an in-flight stage are
  > visible to an observer that opts in under UR-OBS-4, and remain invisible to
  > later stages by default. UR-STG-5 is satisfied by the query filter rather
  > than by rollback, so an interrupted stage's objects may be physically present
  > in the store while being returned by no stage-facing query, until the discard
  > of UR-OBS-4 removes them.

- **UR-STG-6 (Must)** — An interrupted or failed stage shall be re-runnable, and
  re-running a completed stage shall replace the objects it wrote **and the
  parent edges it asserted** (UR-RES-5) rather than duplicating either. Objects
  written by other stages shall be left untouched, including objects that the
  re-running stage had attached.
  *Acceptance:* running the same stage twice yields the same object count and
  the same edge count as running it once; re-running a `cells` stage that had
  attached existing nuclei leaves those nuclei unchanged, and leaves them
  unattached until the re-run asserts its edges.

- **UR-STG-7 (Must)** — **The workspace format and the stage-execution interface
  shall be designed so that tile-level checkpointing within a stage can be added
  later without a breaking change to either.** Specifically, the stage state
  record shall reserve representation for per-tile completion, and stage
  execution shall be structured around a resumable unit of work even though v1
  only ever resumes at stage granularity.
  *Acceptance:* a documented design note identifies the schema fields and
  interface points that a future tile-level implementation would populate, and
  a review confirms no v1 API would need to change to support it.

  > Recorded as a requirement rather than an aspiration because the cost of
  > retrofitting resumability into a format and an execution model that did not
  > anticipate it is high, and the cost of anticipating it now is low.

- **UR-STG-8 (Should)** — Re-running a stage shall invalidate the stages that
  depend on it, or refuse to proceed until they are invalidated, so that
  downstream results cannot silently reference replaced parents.
  *Acceptance:* re-running `nuclei` marks a dependent `cells` stage as stale;
  querying `cells` afterwards reports staleness rather than returning objects
  whose parents no longer exist.

- **UR-STG-9 (Should)** — The workspace shall be a single file, or a directory
  whose location is a single path, so that a complete analysis can be copied or
  archived as one unit.

- **UR-STG-10 (Must)** — The workspace shall **declare its layers up front**,
  each as either semantic or primitive. Semantic layers carry an explicit
  ordering rooted at the pixel layer, branching permitted — `vessels` and
  `glands` may both sit above `tissue` without relating to each other. Primitive
  layers are declared by name alone: any number, in no order, outside the
  hierarchy. The declaration shall be queryable without running anything, and
  each stage shall declare the layers it writes.
  *Acceptance:* a workspace reports its semantic hierarchy and its primitive
  layers, and for each layer the stages that write it, before any stage has run;
  writing an object to an undeclared layer fails with a diagnostic.

- **UR-STG-11 (Should)** — Staleness (UR-STG-8) shall propagate along the
  semantic layer ordering and along the derived-from relation, as well as along
  declared stage dependencies, so that invalidating a layer marks the layers
  whose objects have parents in it or were built from it.
  *Acceptance:* re-running the stage that writes `tissue` marks `cells` and
  `nuclei` stale even where no stage dependency was declared between them;
  re-running a stage that writes a primitive layer marks the semantic layers
  derived from it stale.

- **UR-STG-12 (Must)** — A primitive layer shall be **droppable**: the workspace
  shall support discarding all objects of a primitive layer, and shall record
  whether each primitive layer was retained or dropped. Dropping shall not
  invalidate the objects derived from it (UR-RES-16) and shall not mark any
  semantic layer stale.
  *Acceptance:* dropping a superpixel layer holding more objects than the
  reference object count leaves every semantic layer complete and queryable, and
  the workspace reports that layer as dropped rather than as never run.

- **UR-STG-13 (Must)** — A stage shall be able to **declare an imported file in
  place of a pipeline**: the kind of file, its path, the label policy and, for a
  label mask, the labels its values map to. Such a stage writes exactly one layer
  and has no pipeline, no input from the workspace, no written raster and no
  restriction. The declaration is part of the stage's record, so another path is
  a changed stage and marks it and its dependents stale. A pipeline file shall
  carry such a stage, and a run shall be able to replace the path for one stage,
  so that one file serves many slides.
  *Acceptance:* the record round-trips and is legible from the store alone; a
  declaration that mixes an import with any of the above is refused naming the
  stage; redeclaring with another path marks the stage stale; a slide run imports
  from the file's path or from the path given for the run, and refuses a path for
  a stage that imports nothing before it creates or declares anything
  (`tests/workspace/test_stage_registry.cpp`,
  `tests/run/test_pipeline_file.cpp`, `tests/run/test_slide_run.cpp`).

- **UR-STG-14 (Must)** — A stage shall be able to **select the objects of one
  layer and run a rule over them** in place of a pipeline: the selection as an
  object query naming the layer, the rule by catalog name with its parameters.
  Such a stage annotates that layer only, writes no object, reads no raster and has no
  restriction; it writes one raster exactly when its rule writes one, of the rule's sample
  type and plane count, which is checked before the run; its rule may assert parent edges
  for objects (UR-RES-5), which
  a re-run discards; the declaration is part of its record, so other parameters are
  a changed stage and mark it and its dependents stale; a rule's parameters that
  name a layer or a stage must be declared as reads or dependencies, else the run
  is refused naming both.
  *Acceptance:* the record round-trips (`tests/workspace/test_stage_definition.cpp`);
  mixed declarations are refused (`test_stage_registry.cpp`); redeclaring with
  other parameters marks the stage stale; the run annotates exactly the selected
  objects and goes stale with the layer's producer (`test_object_stage.cpp`).

## 11. Execution and resources

- **UR-EXE-1 (Must)** — The library shall offer two execution modes:
  **lazy**, in which a pipeline is evaluated on demand per requested block, and
  **eager**, in which an explicit stage run streams the whole slide or ROI for
  operations needing global context or a persisted result.
  *Acceptance:* constructing a lazy pipeline performs no pixel computation,
  demonstrated by instrumentation.

- **UR-EXE-2 (Must)** — Peak memory shall be bounded by a caller-configurable
  ceiling that is independent of both slide size and object count, with a
  documented default. The ceiling shall cover raster tiles, object accumulation
  and store buffers together, not raster processing alone.
  *Acceptance:* a full three-stage run over the reference slide producing the
  reference object count, with a 2 GB ceiling, keeps measured peak RSS below the
  ceiling plus a documented allowance.

- **UR-EXE-3 (Must)** — The library shall parallelise work internally across a
  configurable worker pool, defaulting to hardware concurrency, with
  single-threaded operation available by configuration.
  *Acceptance:* throughput on the reference slide improves materially from 1 to
  4 workers; results are identical in both cases (see UR-QA-3).

- **UR-EXE-4 (Must)** — Long-running stages shall report progress and be
  cancellable, with cancellation taking effect promptly and leaving the
  workspace in the consistent state required by UR-STG-5.
  *Acceptance:* cancellation during a stage returns within a documented bound
  and leaves no partial objects visible.

- **UR-EXE-5 (Must)** — Errors shall be reported as documented exception types
  carrying actionable context (stage, operation, tile coordinates, underlying
  cause). A failure in one tile shall not corrupt the workspace or silently
  truncate results.
  *Acceptance:* an injected tile-level failure surfaces an exception naming the
  tile and stage; the stage is recorded as failed, not complete.

- **UR-EXE-6 (Should)** — Tile size shall be configurable, and the default shall
  be chosen from the source slide's native tiling where that information is
  available, to avoid re-decoding the same compressed tiles.

- **UR-EXE-7 (Should)** — Object writes shall be batched into transactions
  rather than committed per object, so that store throughput does not dominate
  a stage's runtime.
  *Acceptance:* writing the reference object count takes a documented and
  measured fraction of total stage time.

- **UR-EXE-8 (Should)** — On the **reference configuration** — a 12-core
  x86-64 machine, 32 GB RAM, and a local NVMe SSD with at least 20% free
  capacity — segmentation followed by classification of the reference slide
  shall complete **within 30 minutes end to end** at the reference object
  count, and within 10 minutes at 3 million objects. "End to end" means
  decode, compute, seam merge, object write and classification write,
  committed.
  *Acceptance:* both figures measured on the reference configuration and
  reported per run. Exceeding them is a performance regression, not a
  functional failure.

  > The reference configuration is named because every figure behind this
  > requirement is storage-bound. The measurements it rests on were taken on a
  > DRAM-less consumer SATA SSD near capacity, where the store's random-write
  > workload is close to worst case; a target quoted without its storage class
  > cannot be compared against anything.

  > 10 million objects on the reference slide is a packing limit, not a typical
  > case: 500 mm² of tissue at one object per 50 µm² is 8 µm mean spacing with
  > no background at all. A realistic section at the same density yields 3 to 6
  > million, which is why the requirement states both.

  > **The budget holds only if annotations reach the store in object order.**
  > Measured at ten million label assertions: 56 seconds ordered against 23
  > minutes shuffled, a factor of 24.6 that is larger than anything else
  > bearing on this requirement. It is a property of how an annotating stage is
  > scheduled, not of the store (SDS 03 §3.7). The realistic order — tiles
  > completed out of sequence, objects contiguous within a tile — measures 36.6
  > seconds, so the current schedule satisfies this comfortably. The condition
  > is stated because nothing enforces it: a stage annotating from a spatial
  > query rather than a tile sweep would fall into the shuffled case.

- **UR-EXE-9 (Should)** — Slides processed concurrently shall each hold their
  own workspace, and concurrency shall not degrade per-slide time by more than
  40% for a slide count up to the lesser of the core count and available RAM
  divided by the memory ceiling.
  *Acceptance:* per-slide wall-clock time at that concurrency is within 1.4× of
  the single-slide figure of UR-EXE-8, on the same configuration.

  > Stated as a scaling claim rather than an absolute, as UR-EXE-3 is.
  > Concurrent slides contend for one device, so linear scaling is not
  > available and should not be promised.

- **UR-EXE-10 (Must)** — A **cancelled stage** shall be left in a state of its
  own, distinct from failed, and the store shall say how each run of a stage
  ended. A cancelled stage has status `Cancelled` and the outcome `cancelled`; a
  failed one has the text of its error as outcome, at most 4096 bytes. A complete
  stage has an empty outcome and the run's counters, one JSON object, when it was
  completed by this library version or later; a stage completed before the
  migration to format version 3 has no counters. A failed or cancelled one has
  the empty object, and a stage set running again has none. A cancellation seen
  before the run starts (the token already cancelled, or cancelled while the
  run's preparations are checked) leaves any stage as it was, with
  `CancelledError`; a cancellation after the run starts leaves it `Cancelled`.
  The counters are integers under the keys `objectsWritten`, `edgesAsserted`,
  `derivedEdges`, `truncatedObjects`, `droppedPixels`, `removedObjects`,
  `keptWholeObjects`, `oversizeObjects`, `objectsImported`, `labelsRegistered`,
  `featuresSkipped`, `objectsAnnotated` and `objectsSkipped`; `objectsImported`
  and `featuresSkipped` are 0 for a stage with a pipeline or an object rule,
  `labelsRegistered` is 0 for a stage with a pipeline, `objectsAnnotated` and
  `objectsSkipped` are 0 for a stage with a pipeline or an import. A stage
  completed before the import counters existed keeps the first eight keys, and
  one completed before the object-stage counters existed keeps eleven.
  `Cancelled` behaves as `Failed` for dependents and for re-running. Status,
  outcome and counters are part of the store format (version 3), and a writable
  open of an older store migrates it.
  *Acceptance:* cancelling a run mid-stage leaves the stage `Cancelled` with
  outcome `cancelled`, its dependents blocked and the stage runnable again; stores
  of versions 1 and 2 open writably as version 3 with their content unchanged.

## 12. Extensibility

- **UR-EXT-1 (Must)** — The library shall expose a documented public
  `Operation` interface that users can implement to add processing steps.

- **UR-EXT-2 (Must)** — Built-in operations shall use the same public interface
  as user-supplied ones, with no privileged access to internals.
  *Acceptance:* at least one built-in filter is demonstrably implementable
  outside the library using only public headers.

- **UR-EXT-3 (Must)** — The `Operation` interface shall include an explicit halo
  declaration, and the framework shall supply the declared border context so
  neighbourhood operations are correct at tile seams.
  *Acceptance:* a custom operation declaring a halo of N produces output
  identical to single-tile processing; declaring a halo of 0 for an operation
  that needs one produces a detectable seam, confirming the mechanism is what
  provides correctness.

- **UR-EXT-4 (Must)** — The framework shall supply tiling, memory budgeting,
  threading, progress, cancellation and object persistence to every operation,
  so implementers write only per-tile computation and object emission.
  *Acceptance:* the reference custom operation from UR-EXT-2 contains no
  threading, memory-management or storage code.

- **UR-EXT-5 (Should)** — Users shall be able to define custom stages that emit
  objects into the workspace through the same mechanism as built-in stages, and
  to define custom per-object measurements.
  *Acceptance:* a user-defined stage's objects are indistinguishable in the
  store from built-in ones, and participate in parent relations and queries.

## 13. API and language bindings

- **UR-API-1 (Must)** — The public C++ API shall be designed to be wrappable in
  a Python extension module without modification, following the pattern used by
  `slideio-python`. Bindings are not delivered in this repository.

- **UR-API-2 (Must)** — Public headers shall avoid constructs hostile to
  binding and to ABI stability: no templates in the public API, no STL
  containers in exported signatures, implementation hidden behind opaque
  handles or pimpl.
  *Acceptance:* header review against a documented checklist, enforced in CI.

- **UR-API-3 (Must)** — Raster data shall be exposed as contiguous buffers with
  explicit shape, stride and data type, mappable to a NumPy array without a
  copy.
  *Acceptance:* a proof-of-concept binding reads a processed block as a NumPy
  array with no data copy.

- **UR-API-4 (Must)** — The cursor abstraction (UR-RES-2) shall be expressible
  as a Python iterator without materialising the underlying result set, and
  object geometry and measurements shall be convertible to NumPy arrays per
  object or per batch.
  *Acceptance:* a proof-of-concept binding iterates a 10-million-object stage
  from Python within the memory ceiling.

- **UR-API-5 (Must)** — All errors shall be reported through a documented,
  bounded exception hierarchy; no exception shall escape that hierarchy across
  the public API boundary.

- **UR-API-6 (Must)** — The library shall follow semantic versioning. Breaking
  changes to the public API shall be recorded in a maintained breaking-changes
  document, and changes to the workspace/store format shall be recorded there
  with their compatibility implications (UR-RES-12).

- **UR-API-7 (Should)** — The public API shall be documented with Doxygen, and
  every public entity shall carry documentation.
  *Acceptance:* the documentation build produces no undocumented-entity
  warnings.

- **UR-API-8 (Must)** — A workspace shall **describe itself** as one JSON object,
  so that a tool can read what it holds without linking the library's types: the
  slide and pixel size, provenance, layers with object counts, rasters, stages
  with status, dependencies, run blocker, outcome, counters and record,
  vocabulary and measurement names. It shall work on a read-only workspace, also
  while another handle or process runs a stage. Object counts cover complete
  stages only. The parts are read one after another, not as one snapshot.
  *Acceptance:* a read-only observer describes a workspace while a writer runs a
  stage, without error and counting only complete stages' objects
  (`tests/run/test_workspace_summary.cpp`).

## 14. Platform, build and quality

- **UR-BLD-1 (Must)** — The library shall build and pass its tests on Windows,
  Linux and macOS.
  *Acceptance:* CI is green on all three.

- **UR-BLD-2 (Must)** — The library shall target C++17, build with CMake, and
  manage dependencies with Conan, consistent with SlideIO.

- **UR-BLD-3 (Must)** — OpenCV shall be the computational backend for filtering,
  morphology, contour extraction and connected components.

- **UR-BLD-4 (Must)** — **The project intends to migrate to OpenCV 5 once it is
  available on the Conan server.** Until then, OpenCV 4's `cv::Mat` covers eight
  of the eleven channel data types in UR-IMG-8, having no depth for `UInt32`,
  `Int64` or `UInt64`; OpenCV 5 adds `CV_32U`, `CV_64S` and `CV_64U` and closes
  the gap.

  Nothing in the requirements shall encode the OpenCV 4 type set as a fixed
  limitation. Algorithms declare their supported types (UR-IMG-11) and the
  matrix is generated (UR-IMG-12), so migration widens the declarations without
  changing a requirement, an API, or a stored artifact.
  *Acceptance:* a review confirms no requirement, public API or store schema
  names the OpenCV 4 type set; the type-support matrix is derived at build time
  from the backend in use.

  > Recorded so that a temporary backend limitation is not mistaken for an
  > architectural one, and so the migration is a configuration change rather
  > than a redesign.

- **UR-BLD-5 (Must)** — SQLite, with its R*Tree module enabled, shall back the
  object store. It is already a SlideIO dependency, so this adds no new
  third-party surface.

- **UR-BLD-6 (Must)** — All dependencies shall carry licences compatible with
  the project's own open-source licence, and the dependency set with licences
  shall be documented and kept current.

- **UR-BLD-7 (Should)** — The build shall not require a SlideIO source tree;
  depending on released SlideIO packages shall be sufficient.

  > **Development route, pending a release.** No SlideIO release yet contains
  > the scene-source seam this project depends on. Until one does, SlideIO is
  > the git submodule `extern/slideio`, pinned to a commit, built with its own
  > `install.py` and installed to a local prefix. This project's build still
  > reaches it only through `find_package(slideio)` and `slideio::slideio`, so
  > it sees SlideIO's installed headers and nothing else, and switching to a
  > released package changes where the package is found, not the build.

- **UR-QA-1 (Must)** — Every requirement in this document shall be covered by at
  least one automated test, with a maintained traceability mapping from
  requirement ID to test.

- **UR-QA-2 (Must)** — Correctness of tiled processing shall be verified by
  comparing whole-slide output against single-tile reference output on images
  small enough to process in one tile, for every operation.

- **UR-QA-3 (Must)** — **Results shall be deterministic and invariant to worker
  count and tile size.** Repeated runs of the same pipeline on the same input
  shall produce identical output, including object identifiers and their
  ordering.
  *Acceptance:* a test runs a segmentation stage across the cross-product of
  {1, 4, 8} workers and {512, 1024, 4096} tile sizes and asserts byte-identical
  exported results.

  > Without this, no user can write a regression test against the library's
  > output, and no result can be reproduced from a publication. Note that it
  > constrains the implementation: object identifiers and any cross-tile
  > reduction must use a canonical ordering (for example by tile coordinate)
  > rather than completion order.

  > Object identifiers are derived from each object's anchor pixel — its
  > topmost-then-leftmost pixel in level-0 slide coordinates — which is a
  > property of the geometry alone and therefore invariant to tile size and
  > worker count by construction. Identifiers keyed off tile index or write
  > order are **not** tile-size invariant and do not satisfy this requirement.

- **UR-QA-4 (Must)** — **Interruption shall not change results.** A stage killed
  mid-run and then re-run shall produce output identical to the same stage run
  without interruption.
  *Acceptance:* a test terminates the process during a stage, reopens the
  workspace, re-runs the stage, and asserts its exported results are
  byte-identical to an uninterrupted run.

- **UR-QA-5 (Must)** — The test suite shall include scale tests exercising the
  memory ceiling, the reference object count, and a pixel count exceeding 2^31
  (UR-IMG-2), runnable in CI or clearly marked as requiring a larger runner.

- **UR-QA-6 (Must)** — Every operation shall be tested against **every channel
  data type** in UR-IMG-8: supported types for numerical correctness,
  unsupported types for the declared error of UR-IMG-11. Mixed-type
  multi-channel scenes shall be covered.
  *Acceptance:* the generated support matrix (UR-IMG-12) has a corresponding
  test for each cell.

- **UR-QA-7 (Should)** — The library shall be free of memory errors and leaks
  under sanitizer and Valgrind runs on the core test suite.

---

## 15. Non-goals

The following are deliberately **out of scope for v1**. They are recorded so
that they are added, if ever, by decision rather than by drift.

| Not in v1 | Rationale |
|---|---|
| **Tile-level checkpointing within a stage** | Deferred, but the format and execution model must accommodate it without a breaking change (UR-STG-7). |
| **Tiling / dataset generation for ML** | Valuable, but a distinct concern with its own requirements. Revisit after the core is stable. |
| **ML model inference** (ONNX, OpenVINO, libtorch) | Large dependency surface, and would raise EU AI Act considerations for any downstream clinical integrator. The result of external inference enters through the import of a label mask (UR-RES-21) or of GeoJSON (UR-RES-20). |
| **Distributed or multi-machine execution** | Single-machine scale is sufficient for the stated targets; the workspace format should not preclude it. |
| **Concurrent writers to one workspace** | One writer at a time. Concurrent *readers* alongside a writer are **required** — see UR-OBS-1. |
| **Image viewing or GUI** | Belongs in `slideio-view` or QuPath. |
| **Annotation authoring / editing** | The library imports and exports annotations; it does not provide editing. |
| **Writing WSI formats** | Delegated to `slideio-converter`. |
| **GPU acceleration** | Not required to meet the stated performance goals. The `Operation` interface should not preclude it later. |
| **Registration / stitching of multiple slides** | A separate problem domain. |
| **Python bindings in this repository** | The C++ API is constrained to be bindable; bindings ship separately. |

## 16. Assumptions and dependencies

1. SlideIO provides format decoding, pyramid access, scene metadata and
   resolution calibration; this project adds no format drivers.
2. The SlideIO `Scene` contract is **stable**, and its type model
   accommodates the channel data types intermediate results require — it
   carries `DT_Float16`, `DT_Float32` and `DT_Float64`, and `TransformerScene`
   already assigns a type per channel. It was, until the extension seam of
   question 3's closure, also **closed**: `cvscene.hpp` is deliberately not
   installed, because it includes `<opencv2/core.hpp>` and shipping it would
   make OpenCV a public dependency of SlideIO. This project therefore depends
   on SlideIO as a reader *and* contributes the seam by which a computed scene
   is constructed, rather than implementing `Scene` from outside. *The original
   wording of this assumption — "stable enough to implement against" — bundled
   two claims and failed on the second.*
3. `slideio-converter` is available for writing pyramidal TIFF output.
4. OpenCV is available on all target platforms via Conan.
5. SQLite is available with the R*Tree module enabled on all target platforms,
   and sustains the insert and query rates the reference object count implies.
   *Measured and holding, against UR-EXE-8's bar and with the physical-key
   scheme of SDS 03 §3.12 — see the resolution of question 4.*
6. A workspace is written by one process at a time.
7. Test slides representative of the supported formats are available, including
   at least one slide at or near the reference size and one analysis reaching
   the reference object count.
8. The project is open-source under a permissive licence; the specific licence
   is to be confirmed.

## 17. Open questions

Numbers are not reused. A question resolved after this document was first
issued keeps its number here as a gap and appears in the table below — question
8 is the first.

| # | Question | Why it matters |
|---|---|---|
| 1 | Which open-source licence? | Determines dependency compatibility (UR-BLD-6) and downstream adoption. |
| 2 | Minimum supported SlideIO version, pinned or a range? | Affects UR-BLD-7 and the release process. The floor is the first release carrying the scene-source seam (SlideIO PR #86); until it exists, development pins the `extern/slideio` submodule to a commit. |
| 5 | How is geometry encoded in the store — WKB, a compact custom encoding, or simplified contours? | Drives store size, query cost and GeoJSON export speed at 10 million objects. Coordinates must be 64-bit-safe per UR-IMG-2. |
| 6 | Is `Float16` computed natively or promoted to `Float32`? | OpenCV has `CV_16F` storage but limited arithmetic on it; promotion changes rounding and must be declared per algorithm under UR-IMG-11. |
| 11 | Is a stable C ABI wanted later for non-Python bindings? | Cheap to accommodate in the API design now, expensive to retrofit. |
| 12 | Should an observer be able to *cancel* a running stage, or only watch it? | Turns the viewer from an observer into a controller, which needs a second channel and a permission model. Out of scope as §9a stands. |
| 13 | What is the journal retention default — unbounded, a row count, or truncate-on-stage-complete? | Trades journal size against how far back a late-joining observer can replay (UR-OBS-7). |
| 14 | Should the journal record read activity, or only writes? | Relevant only if an audit trail is ever wanted; adds write load for no benefit to the scenario §9a states. |
| 15 | **UR-PIX-3 requires Canny and states its acceptance as "matches a single-tile reference", without tolerance. Canny's hysteresis stage tracks edge chains of unbounded length, which no fixed halo makes exact.** Should the acceptance gain a stated bound, should Canny be specified as a documented approximation, or should it move out of v1? | Surfaced by resolving question 7. As written the requirement cannot be met unconditionally by a tiled implementation, so one of the three must give. Affects UR-PIX-3 and `06-algorithm.md` §6.4. |

**Resolved during review** — recorded so the reasoning is not relitigated:

| Question | Resolution |
|---|---|
| Mixed per-channel data types | No library-level restriction and no normalisation (UR-IMG-9). The caller selects channels; each algorithm declares its channel arity and any type requirement (UR-ALG-2, UR-ALG-3). |
| The OpenCV 4 type gap | Temporary. Migration to OpenCV 5 is planned once it reaches the Conan server (UR-BLD-4); nothing may encode the OpenCV 4 type set as fixed. |
| OpenCV API compatibility | None taken. Same spirit, own names, parameters and numerics — which is why every algorithm needs its own correctness reference (UR-ALG-6). |
| Layer ordering, parents and declaration | Layers branch — a tree rooted at the pixel layer, not a single stack. A parent must lie in *some* lower layer, not necessarily the adjacent one. Layers are declared by the workspace up front (UR-RES-13, UR-RES-14, UR-STG-10). |
| Primitive vs semantic layers | Two kinds of layer. Semantic layers form the branching containment hierarchy rooted at the pixel layer and are the only participants in parent edges. Primitive layers are arbitrary — any number, unordered, outside the hierarchy, droppable — and are linked to semantic objects by the many-to-many derived-from relation (UR-RES-16, UR-STG-10, UR-STG-12). |
| Free-form vs controlled class labels | Controlled, but not closed. The library ships a documented, versioned standard vocabulary, and a workspace may add labels of its own at any time, marked as local wherever they are reported (UR-RES-17 .. UR-RES-19). |
| The v1 standard vocabulary (was question 8) | Ten labels: `tumour`, `stroma`, `necrosis`, `immune`, `lymphocyte`, `positive`, `negative`, `artefact`, `ignore`, `other`. Specified with definitions and conventional layers in SDS `02-config.md` §2.2. The question's rule — "cover what the shipped algorithms emit, so downstream of question 7" — did not survive checking: no v1 operation emits a label, so that rule yields the empty set and the dependency on question 7 is weak. The vocabulary's actual job is clean import under `ImportPolicy::Strict` and a shared spine for user classification stages, both of which are v1. No `tissue` label, because that is a layer name; `tumour` is one label used at both region and cell scale, because the layer distinguishes them. |
| Target throughput (was question 10) | **30 minutes**, for segmentation and classification of the reference slide at the reference object count, on a named reference configuration — now UR-EXE-8, with UR-EXE-9 covering batch. The bar had to name hardware: every figure behind it is storage-bound, and the spike's measurements were taken on a DRAM-less SATA SSD near capacity. It also had to name the *work*, not a rate: a throughput figure in objects per second is gameable by moving work out of the measured phase. |
| SQLite and R\*Tree at the reference object count (was question 4) | **Yes, conditional on the physical-key scheme.** The spike measured query cost scaling with result size rather than store size — the property the design needs — realistic viewer viewports at 2 to 39 ms including geometry, and UR-OBS-1's concurrent reader holding exactly: 69,477 queries during an active 10M write, zero errors, no measurable writer slowdown. Against UR-EXE-8's 30 minutes the two insert schemes diverge decisively: sequential primary keys take 7.7 minutes, 26% of budget; **anchor-derived primary keys take 31.6 minutes and exceed the entire budget before a pixel is read.** So the anchor remains the logical identity UR-QA-3 requires and the physical key becomes a monotonic rowid with a unique index on it (SDS 03 §3.12). **Both measurements were taken on 2026-10-10.** The rowid scheme returns **2.39×** of the insert penalty, costs nothing in space — the store is 103 MB *smaller* than the anchor-keyed one, because random inserts leave pages two-thirds full while appends pack them — and adds 6 µs to `get(ObjectId)`; sorting each batch by anchor, offered as a cheaper partial measure, measured 18% **slower** and is ruled out. The annotation pass is cheap when ordered and ruinous when not: ten million label assertions cost **56 seconds** in ascending object order against **23 minutes** shuffled. Both assertion tables become `WITHOUT ROWID` on their natural key, which is the reverse of the objects table's answer and 2.6× smaller, and measurement names are interned for a further 808 MB per slide (SDS 03 §3.7). |
| One workspace per slide (was question 9) | **Exactly one.** Forced by UR-EXE-9: batch processing needs N slides to be N independent single-writer stores, which satisfies Assumption 6 without coordination. A shared multi-slide workspace serialises every writer and makes batch concurrency unavailable. It also keeps UR-STG-9's archiving unit coherent now that a workspace holds rasters beside its store — one directory is one slide's results. |
| Float intermediates and the `Scene` model (was question 3) | **Closed on a direction.** The type model carries floats and always did; the failure was reachability — `cvscene.hpp` and `sceneinternal.hpp` are not installed, `Scene`'s constructor is private, and the one public-looking extension point (`Transformation`) is undiagnosed undefined behaviour when subclassed from outside. The direction: **SlideIO gains a public extension seam** — `ISceneSource` (how to read), `SceneMetadata` (what the scene is, carrying a `DataType` per channel), and `makeScene` — none of which leaks OpenCV into public headers, which is the constraint that caused the closure in the first place. `slideio-processor` implements `ISceneSource`; `Pipeline::asScene()` becomes reachable and SDS 05's raster architecture survives intact. Designed in `superpowers/specs/2026-10-08-scene-source-design.md`, planned in `superpowers/plans/2026-10-08-scene-source.md`. Chosen over giving `pipeline` its own raster type (the spike's own recommendation) because it keeps one scene abstraction across both projects; chosen over consuming SlideIO's internal headers, which would make OpenCV a shared ABI surface. |
| Conditions on question 3's closure | The direction holds **only if** three things are done, and the closure should be reopened if any is refused. **(1)** The scene-source plan lands in SlideIO. **Delivered**: merged as SlideIO PR #86 on 2026-10-17. **(2)** `CVScene::initializeSceneBlock` is fixed upstream: it sizes a block from channel **0**'s type regardless of which channels were asked for, so a mixed-type scene silently returns a mis-sized block, and for a source-backed scene that is a buffer overrun rather than a wrong answer. **Partly met in the same PR**: a block is now typed by the first channel requested (`CVScene::blockDataType`), for every driver, so a same-type request on a channel other than 0 is correct. A request mixing types is rejected only by the computed-scene adapter; every other driver still returns a block typed by the first channel. **Open**: filed as SlideIO #90. **(3)** `makeTransformationCopy`'s undiagnosed downcast is fixed: a public abstract class whose misuse is silent undefined behaviour must either reject unknown subclasses or stop being public. **Open**: filed as SlideIO #89. **Amended in 0.12:** the closure stands while (2) and (3) are open, and is reopened only if either fix is refused. Neither gap reaches `slideio-processor`: computed scenes already reject mixed-type requests, and the library never subclasses `Transformation`. |
| OME-TIFF and mixed channel types (was question 16) | **Not accepted.** One OME-XML `Pixels` element states one type for every channel it holds, so `convertScene` raises `slideio::RuntimeError` for an OME-TIFF channel range of mixed types (SlideIO PR #86; before it, such a file was written and its metadata contradicted its pixels). A computed scene with mixed output types exports to OME-TIFF one same-type channel range per file through `ConverterParameters::setChannelRange`. SVS is stricter: it checks every channel of the scene and ignores the channel range, so a mixed-type scene cannot be exported to SVS at all. UR-IMG-9 is unaffected: it constrains what the library carries, not what one file format can hold. |
| Mixed channel types are read one channel per call | Not a loss, and worth recording because it looks like one. `cv::Mat` carries one depth for all its channels, so no single `readBlock` can deliver a block spanning `Byte` and `Float32` — a restriction of every SlideIO scene, not of computed ones. Each channel reads back losslessly on its own call, `SceneMetadata::channelDataTypes` declares the mix so a consumer can group its requests, and `core::BlockView` is planar with a `DataType` per plane for exactly this reason (SDS 01 §1.8, SDS 05). |
| The v1 algorithm catalog (was question 7) | **Amended 2027-01-02 (0.41):** thirty-nine operations; UR-SEG-21 is answered by `measure.spots`. **Amended 2027-01-02 (0.40):** thirty-eight operations; UR-SEG-20 is answered by `pixel.texture`. **Amended 2027-01-01 (0.39):** thirty-seven operations; UR-SEG-19 is answered by `measure.texture`. **Amended 2026-12-31 (0.36):** still thirty-six operations; UR-SEG-18 is answered by a setting of `segment.refine_objects`. **Amended 2026-12-29 (0.31):** thirty-six operations; UR-PIX-13 is answered by `pixel.blob_response` and UR-SEG-15 by `segment.local_maxima`, so the two columns of SDS `06-algorithm.md` §6.10 still exhaust each other. **Amended 2026-12-27 (0.26):** thirty-four operations; UR-PIX-10, UR-PIX-11, UR-PIX-12 and UR-SEG-14 are answered by `pixel.math`, `pixel.rescale`, `pixel.from_auxiliary` and `measure.intensity`, and UR-SEG-13 by two parameters of `segment.contours`, so the two columns of SDS `06-algorithm.md` §6.10 still exhaust each other. **Amended 2026-12-11 (0.24):** thirty operations; UR-SEG-12 is answered by `segment.expand_cells`, which grows each nucleus of a layer into a cell by a radius, so the two columns of SDS `06-algorithm.md` §6.10 still exhaust each other. **Amended 2026-12-11 (0.23):** twenty-nine operations; UR-SEG-11 is answered by `segment.refine_objects`, which revisits query-selected objects and replaces each by what a chain segments inside it, and `pixel.distance_weight`, the surface that chain's watershed floods, so the two columns of SDS `06-algorithm.md` §6.10 still exhaust each other. **Amended 2026-12-06 (0.21):** twenty-seven operations; UR-SEG-9 is answered by `segment.multiresolution`, partition-seeded Baatz & Schäpe region merging, so the two columns of SDS `06-algorithm.md` §6.10 exhaust each other again and the closure is a derivation once more, not only a decision. **Amended 2026-12-03 (0.19):** twenty-six operations; UR-PIX-5 now covers multi-class Otsu and percentile thresholding, and `pixel.threshold_multi_otsu` and `pixel.threshold_percentile` were added, histogram thresholds like `pixel.threshold_otsu` that take the cut-off from the slide's own histogram. **Amended 2026-11-26 (0.16):** twenty-four operations; UR-PIX-9 added `pixel.remove_large_objects`, which drops stained areas too large to be nuclei before `segment.watershed`. **Amended 2026-11-25 (0.14):** twenty-three operations; UR-PIX-7 and UR-PIX-8 added `pixel.distance_transform` and `pixel.fill_holes`, which `segment.watershed` and the mask-cleaning pipelines need. The counts and the requirement ranges in the older entries below are as they stood then. **Amended 2026-11-19 (0.13):** twenty-one operations; `measure.object_measurements` was withdrawn because the segmenters measure their own objects, and UR-SEG-5 now maps to their measurement selection; see SDS `06-algorithm.md` §6.10. As first resolved: closed at twenty-two operations, enumerated with arity and halo in SDS `06-algorithm.md` §6.10. The list is UR-PIX-1..6, UR-IMG-13 and UR-SEG-1..7 exhausted rather than a selection from them — every entry answers a Must or Should, and every Must and Should has an entry or a framework mechanism. Ten filter and morphology operations received catalog names for the first time, which is durable contract because a stage records the name and replays it (UR-STG-4). **Amended in 0.11:** UR-SEG-9 was added after this resolution was taken, and v1 ships no operation for it, so the two columns no longer exhaust each other. The catalog remains closed at twenty-two; what changed is that the closure is now a decision rather than a derivation, and SDS 06 §6.10 records it as such. |
| Watershed in v1 (was question 7) | **Marker-controlled watershed is in v1**; unseeded watershed is not. The earlier exclusion rested on basin reach being unbounded, which is true only of the unseeded variant. With markers, a basin grows until it meets a neighbour, so reach is bounded by marker spacing (~28 px for nuclei at 0.25 µm/px) rather than by component size — a clump inside a fifty-tile sheet is still a local decision. `maximumMarkerSpacingPx` derives the halo and is enforced: a pixel further than that from any marker in context throws, which keeps UR-QA-2 exact rather than letting the result depend on tile position. Unseeded watershed stays out, and not as a deferral — it needs a post-merge pass the design does not have. |
| Multi-resolution coarse-to-fine (arising from question 7) | A supported pattern, not a user-assembled workaround. A coarse stage runs at a level where the whole slide fits (10⁸ px at level 3–4) and writes regions; a fine stage binds those regions as an auxiliary **raster** — pixels, not a go/no-go mask — and segments detail the coarse level could not resolve. New `core::TileRasterSource` and `makeLayerRasterSource`, `Pipeline::auxiliaryRaster`, `OperationContext::auxiliary`, `StageDefinition::readsLayerAsRaster`. Per-tile and lazy, like the restriction mask it sits beside. The two halves are correct for different reasons — the coarse because the slide fits, the fine because marker flooding is local — and neither inherits the other's argument. Topology is fixed by the coarse pass: refinement moves boundaries, never adds or removes them. |
| Persisted rasters have no parent requirement | Open action. UR-RES-7 requires label and probability maps be *obtainable* as a multi-resolution raster — a lazy scene or a pyramidal TIFF — and the design satisfies it. It does not require them to be **stored as stage products**, with attribution, discard-on-re-run and derived staleness, which is what SDS §3.8 adds. The capability exists because products without a contour — a distance transform, a probability surface, a background estimate — cannot be expressed as objects and so had no way to cross a stage boundary at all. Two consequences need requirement-level decisions rather than design ones: **UR-STG-9's archivable unit changes** from one `.store` file to the workspace directory, and **there is no disk budget anywhere** to bound what rasters may consume, against UR-EXE-2's memory ceiling. |
| Watershed has no parent requirement (arising from question 7) | **Closed in 0.6** by adding UR-SEG-8, separation of touching objects. Recorded because the reasoning is worth keeping: UR-SEG-2 requires connected-component labelling, which merges whatever touches, so nothing obliged the library to separate — yet without separation a nuclear count is a count of clusters and any derived index, a Ki67 index above all, inherits that error. The gap was found by building the §6.10 requirement-to-operation mapping in both directions and noticing one column had an entry the other did not. |
| Superpixels in v1 (was question 7) | Excluded, breaking no commitment — no requirement names them. Primitive layers remain supported by store and workspace (UR-RES-16, UR-STG-12); v1 ships no algorithm that populates one, and GeoJSON import reaches them anyway. No architectural obstacle, unlike watershed. |
| Built-in stain vectors (was question 7) | H&E and H-DAB only, which is exactly UR-PIX-2's floor. Each further built-in vector is published coefficients the library asserts as correct, with a citation and a correctness test to maintain (UR-ALG-6), while `StainVectors::setVector` already covers every other stain at no cost to the caller. |
| External ontology identifiers (was question 8) | Deferred, surface reserved. `labels.ontology_ref` and `StandardVocabulary::ontologyRef` ship in v1 returning empty, because adding a column later would break UR-RES-18's no-migration promise for every store already written, and because UR-API-2 names ABI stability as a design constraint while question 11 still leaves a stable C ABI possible. Populating the field later is only a vocabulary version bump. The mappings themselves are contested for the looser terms and each is an ongoing maintenance obligation. |
| Where a wrong pixel size is corrected (2026-12-05, 0.20) | **On the workspace, not in the pipeline file, and the library does not guess.** A plain TIFF's 72 or 96 dpi default reads as 352.8 or 264.6 um, and SlideIO reports it as the slide's resolution. The caller sets the level-0 pixel size when creating or opening a workspace (`Workspace::create`/`open`, `SlideRun::pixelSizeMicrons`); it is stored in the workspace's `meta` table (store format unchanged, version 2), replaces the scene's value everywhere the workspace uses it, and a change marks every stage stale (UR-STG-8). Not in the pipeline file, because pixel size is a property of the scan, not of the analysis: a file reused on a correctly calibrated slide must not carry an override with it. No guessing, because a threshold (values above 20 um treated as unknown) would put a magic number in a general library and drop the calibration of legitimate low-magnification images; the example scripts keep that rule. **Exports do not check staleness** (as before): between a pixel-size change and the re-run of the stages a direct workspace export writes CSV and GeoJSON with the old stored micrometre values and a TIFF export with the new resolution tag; `SlideRun` and the examples re-run stale stages first. SDS `04-workspace.md` §4.1, `09-run.md` §9.3; design `superpowers/specs/2026-12-05-pixel-size-override-design.md`. |
| Object rules in the catalog (2026-12-28, 0.28) | **In `OperationCatalog`, beside the operations, but not counted among them.** Rules share the catalog and its `describe()`, `describeAll()` and `forEachParameter()`, so a tool reads one registry, but not `count()`, `nameAt()` or `create()`: a rule has no arity, halo or tile fields, and whoever walks the operations must be able to build each of them into a pipeline. Rules have `ruleCount()`, `ruleNameAt()`, `isRule()` and `createRule()`. A rule's name in a pipeline and an operation's name in `objectRule` are each refused by name (UR-STG-14). SDS `05-pipeline.md` 5.3a, `06-algorithm.md` 6.11. |
| Selecting by a label the same pipeline file registers (2026-12-28, 0.28) | **Known limit, not yet lifted.** `SlideRun` declares every stage of a file before it runs any, and a label filter is resolved at declaration, so on a new workspace an object stage cannot select by a non-standard label that a stage of the same file registers (UR-STG-14). Select by the `class` measurement that stage asserts and name the stage with `dependsOn`. SDS `09-run.md` 9.3. |
