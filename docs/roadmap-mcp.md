# Roadmap: slideio-processor as the analysis tool of a pathology MCP server

Status: draft, 2026-12-26. A planning document, not a requirement; items move
into `requirements.md` and a design under `docs/superpowers/specs/` when they
are started.

**Research use only. Not for diagnostic use.**

## 1. Intent

An MCP server lets an agent analyse whole-slide images by composing tools. The
server is a separate project. `slideio-processor` is its quantification tool:
the one that runs classical image analysis at whole-slide scale and keeps the
results in a store the agent can question. It must not duplicate what other
tools of the server do better, and it must not depend on ML inference, which
is optional and external.

The target is CellProfiler-class functionality on a whole slide, plus the
pathology-specific scoring CellProfiler does not have.

## 2. Division of labour across the server's tools

| Concern | Tool | Notes |
|---|---|---|
| Slide metadata, pyramid levels, thumbnails, region reads, channels | SlideIO Python bindings | Its own MCP tool. The processor never re-exposes it. |
| Display, overlays, annotation authoring | slideio-view, QuPath | The processor's store is readable while a stage runs (UR-OBS-1). |
| Deep-learning inference | External inference tool, optional | Nucleus detectors, tissue segmenters, embeddings. Its objects enter the store through import (item 0.5). |
| Classical pipelines, measurements, store, exports | slideio-processor | This roadmap. |
| Handcrafted-feature classifiers | Python operation in the bindings | scikit-learn over features the processor computes (phase 6). |
| Statistics, plots, cohort tables, narrative | Python, or the agent | The processor stops at well-formed numbers. |
| Format writing, registration, ML tiling | slideio-converter, out of scope | Non-goals in `requirements.md` §15. |

## 3. MCP tool surface backed by the processor

The server exposes roughly these tools. Each names the processor feature it
needs; features marked *new* are items below.

| Tool | Backed by |
|---|---|
| `list_operations`, `describe_operation` | Operation catalog as JSON Schema (*new*, 0.1) |
| `describe_workspace` | Workspace summary (*new*, 0.2) |
| `run_pipeline`, `run_stage`, `preview_region` | Run module, pipeline file, ROI and level restriction (exists) |
| `cancel_run`, `run_status` | Cancellation (*new*, 0.3), progress (exists) |
| `query_objects` | ObjectQuery (exists) |
| `summarise_objects` | Aggregate queries (*new*, 1.7) |
| `import_objects` | GeoJSON and label-mask import (*new*, 0.5) |
| `export_results` | CSV, GeoJSON, label mask, raster TIFF (exists) |
| `density_map` | Density rasters (*new*, 2.4) |
| `slide_quality` | QC metrics (*new*, 4.4) |

## 4. Phases

Sizes are rough: S under a week, M one to three weeks, L more. "Tiling" says
how the item stays exact under tiling, since every operation here must
(UR-PIX, UR-SEG).

### Phase 0: framework prerequisites for an agent-driven server

Designed in `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md`
(approved 2026-12-26). Items 0.1 to 0.6 are done in the library; their Python
bindings are separate work.

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 0.1 | *Done (library).* **Operation catalog as JSON Schema.** Each operation's metadata and its parameters as JSON Schema, with types, defaults, ranges, enumerations and units; measurement kinds appear only as the declaration of the `measurements` parameter. Emitted from the registry. | Tool descriptions are generated from it; an agent cannot use what it cannot read. | n/a | S–M |
| 0.2 | *Done (library).* **Workspace summary.** Layers, stages and their state, object counts, measurement names, pixel size, rasters, provenance of each stage, as JSON. | The agent orients itself before asking questions. | n/a | S |
| 0.3 | *Done (library).* **Cancellation of a running stage** with the stage left in a known state. | MCP calls time out; an agent abandons runs. | n/a | M |
| 0.4 | *Done (library).* **Image math and rescale.** `pixel.math`: add, subtract, multiply, divide, minimum and maximum with a constant, a plane or a bound raster; invert, log, exp, abs, clip and scale. `pixel.rescale`: against the whole-slide minimum and maximum, whole-slide percentiles or a given range. `pixel.from_auxiliary`: a raster stored by an earlier stage as the chain's planes. | CellProfiler ImageMath and RescaleIntensity; several later items compose two images. | Per pixel; statistics by reduction. | M |
| 0.5 | *Done (library).* **Import of external objects** from GeoJSON or a label mask into a layer, as a stage; a pipeline file carries it and a run can name another file. | ML results and annotations become first-class store objects. | n/a | M |
| 0.6 | *Done (library).* **Measure-only stage** over an existing layer: `measure.intensity` measures intensity in any plane a chain computes. Shape and compartments of an existing layer are not part of it. | Imported objects get the same measurements as native ones. | Per object with halo. | M |

### Phase 1: core quantification (IHC and fluorescence scoring)

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 1.1 | *Done (library: `IntensityIntegrated` beside the mean, for channels, planes and cell compartments; bindings in plan 4 of the scoring chain).* **Optical-density measurements** per compartment on deconvolved planes: mean, integrated OD. | Positivity thresholds and H-score are defined on OD, not pixel values. | Per object. | S |
| 1.2 | *Done (library: `pixel.blob_response`, `segment.local_maxima`; example in the bindings' blob-seeding plan).* **Local-maxima operation and LoG / DoG blob response** for nucleus seeding. | Dense, touching nuclei are where threshold-plus-distance seeding fails. | Halo of the largest scale; non-maximum suppression is local. | M |
| 1.3 | *Done as documentation (covered by existing controls: blur sigma, `minimumMarkerDistancePx`; `docs/algorithms/nucleus-seeding.md` §8, 2026-12-30; no new operation).* **H-maxima marker control** for the watershed. | Stable declumping; CellProfiler's declump by intensity. | Reconstruction bounded by object size, so per-object halo. | S–M |
| 1.4 | *Done (library: `growth = Propagation` on `segment.expand_cells`, a cheapest path over the cytoplasm plane rather than a watershed, with an optional `intensityCeiling` so that soft-edged dense nuclei do not hold their cells back; bindings follow-up: `ihc_scoring.py` options `--cell-growth`, `--cell-intensity-weight` and `--cell-intensity-ceiling`).* **Propagation mode for secondary objects**: watershed on a cytoplasm plane with nuclei as markers. | CellProfiler's default cell segmentation; expand-cells is pure distance today. | Existing watershed with markers, limited by a distance cap. | M |
| 1.5 | *Done (library: `membraneWidthPx`, `membranePlane` and `membraneThreshold` on `segment.expand_cells`, a third compartment and `membrane.completeness` from 36 sectors; bindings main f71cb9e, 2026-12-31).* **Membrane compartment** as a ring at the cell boundary, with membrane completeness (fraction of boundary above threshold). | HER2 and PD-L1 membrane scoring. | Extension of expand-cells. | M |
| 1.6 | *Done (library: object stages, `object.threshold_classes`; bindings in plan 4 of the scoring chain).* **Object rules**: `object.threshold_classes` (cell-detection design §6), classify-by-bins. Filtering objects by a rule is not built. | Positive/negative and multi-class calls are the basis of every score. | Per object in the store. | M |
| 1.7 | *Done (library: `aggregate` and `Workspace::aggregate`; bindings in plan 4 of the scoring chain).* **Aggregate queries** in the store: count, sum, mean, percentiles, histogram of a measurement over any ObjectQuery, grouped by class, parent region or annotation; density per mm² and area fractions from pixel size. | An agent cannot consume ten million rows; CellProfiler's per-image measurements. | SQL over the existing schema. | M |
| 1.8 | *Done (library: `object.score`, `scoreSummary`; bindings in plan 4 of the scoring chain).* **Scoring report kinds**: positivity percentage, H-score, Allred, per region and per slide. | The numbers pathologists ask for. Depends on 1.1, 1.6, 1.7. | n/a | S |

### Phase 2: spatial relations and summaries

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 2.1 | *Done (library: `object.neighbours`, neighbours within a radius edge to edge, the touching count and the distances to the nearest, over a layer or one class of it; bindings shipped).* **Neighbour queries**: nearest-neighbour distance, neighbours within a radius, per object and as measurements. | Tumour-infiltrating lymphocytes, stroma questions; CellProfiler MeasureObjectNeighbors. | R-tree radius query in the store. | M |
| 2.2 | *Done (library: `object.relate`, a parent edge to the region that holds each object and signed distances to a region boundary, over all regions or one class of them; bindings shipped).* **Distance to a region boundary** (e.g. tumour edge) as a measurement, and parent assignment of objects to regions of another layer. | Invasive-margin analyses; RelateObjects. | Distance transform of the region layer, or store geometry. | M |
| 2.3 | *Done (library: a merging setting of `segment.refine_objects`: touching or within a gap, groups emitted whole or re-split, edges to every source; bindings shipped).* **Merge and unify** in refine-objects: merge touching objects, unify by distance, split by watershed. | SplitOrMergeObjects, ReassignObjectNumbers. | Seam-merged objects already. | M |
| 2.4 | *Done (library: `object.density`, count, density, sum or mean per cell of a coarse grid over any selection, written as a Float64 raster that later stages read; bindings shipped).* **Density rasters**: objects of a class or a measurement binned to a coarse grid, written as a raster. | Hotspot questions; collapses millions of objects for the viewer and the agent. | Per tile aggregate. | S–M |
| 2.5 | *Done (library: `object.overlap`, per object its IoU, matched fraction, overlapping count and coverage against another layer, with an optional parent edge to the best match; the match summary comes with 6.3; bindings shipped).* **Layer overlap**: intersection over union between two layers, per object and summarised. | Compare a segmentation to annotations or to another method; MeasureObjectOverlap. | Store query. | S–M |

### Phase 3: object and tile features

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 3.1 | *Done in part (library: `measure.texture`, Haralick at chosen distances, LBP, entropy and local standard deviation per object of an existing layer; the texture planes for tile-level maps follow as their own design; bindings follow).* **Texture features**: Haralick co-occurrence at chosen scales, local binary patterns, entropy, local standard deviation; per object and per tile. | Chromatin texture; input for the Python classifier and classical tumour-stroma maps. | Per object with halo; per tile by construction. | M–L |
| 3.2 | **Spot and punctum detection per nucleus**: LoG local maxima inside each nucleus counted per channel, ratios. | FISH and RNA-scope signal counting. Depends on 1.2. | Per object. | M |
| 3.3 | **Colocalisation**: Pearson, Manders, overlap coefficients per object and per region over two planes. | MeasureColocalization. | Per object. | S–M |
| 3.4 | **Granularity spectrum** and **radial intensity distribution** per object. | MeasureGranularity, MeasureObjectIntensityDistribution. | Per object with halo of the largest radius. | M |
| 3.5 | **Shape extras**: Feret diameters, minimum bounding rectangle, orientation, ellipse fit, convexity, Zernike moments, Euler number. Check which the Shape kind already has. | Fibre, vessel and gland questions; MeasureObjectSizeShape. | Per object. | S–M |
| 3.6 | **Skeleton per object** and its measurements (branches, length, endpoints). | MeasureObjectSkeleton. Thinning is unbounded as a pixel operation, exact per object. | Object-local. | M |

### Phase 4: normalisation, background and quality control

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 4.1 | **Top-hat, rolling-ball and dark-hole** operations. | Fluorescence background; EnhanceOrSuppressFeatures speckles and holes. | Morphology with radius halo. | S |
| 4.2 | **Stain normalisation** (Reinhard, Macenko) as an operation, using the existing stain-vector estimation. | Thresholds tuned on one slide must transfer to the next. | Per pixel; vectors by reduction. | M |
| 4.3 | **Illumination correction** from a smooth low-level background. | CorrectIllumination; scanners mostly flat-field, so late. | Per pixel from a low pyramid level. | S–M |
| 4.4 | **Slide quality metrics**: per-tile focus score, saturation, pen-mark and artefact masks, tissue-fold detection, tissue coverage. | The agent's first question is whether a slide is usable; MeasureImageQuality. | Per tile plus aggregate. | M |

### Phase 5: tissue structure and pathology-specific tools

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 5.1 | **Ridge and tubeness filters** from Hessian eigenvalues (Frangi, Sato). | Fibres, vessels, collagen; EnhanceOrSuppressFeatures neurites. | Halo of the largest scale. | M |
| 5.2 | **Structure compositions**: lumen and gland as holes in tissue of a size range, fat vacuoles, necrosis as nucleus-free eosinophilic regions, vessels as elongated lumen plus wall. | Common H&E questions answered with existing primitives and object rules. | Compositions of existing operations. | M |
| 5.3 | **Tissue microarray core detection and dearraying** with grid naming. | TMA cohorts; per-core scoring. | Low-level detection, then per-core ROI runs. | M |
| 5.4 | **Superpixels** (SLIC) with seam merging. | Region unit for classification. Last, and only if tile-level texture is too coarse. | Hardest to make tile-invariant. | L |

### Phase 6: classifier tier without deep learning

| # | Item | Why | Tiling | Size |
|---|---|---|---|---|
| 6.1 | **Feature conventions** for the Python operation: per-object and per-tile feature vectors from phases 1 and 3, with names and units. | A classifier needs a stable input. | n/a | S |
| 6.2 | **Python classifier operation**: scikit-learn model applied as an object rule or a tile labeller, trained on annotations from imported objects (0.5). | CellProfiler's ClassifyObjects and the tumour-stroma region classifier, without ONNX or libtorch. | Per object or tile. | M |
| 6.3 | **Validation against annotations** using layer overlap (2.5) and aggregate reports. | The learned-classifier follow-up in the cell-detection design asks for this. | n/a | S |

## 5. Dependencies in one view

```
0.1 catalog ─┐
0.2 summary ─┼─ server can describe and orient
0.3 cancel  ─┘
0.4 image math ──► 3.3 colocalisation, 4.x normalisation
0.5 import ──► 0.6 measure-only ──► 6.2 classifier training, 2.5 overlap
1.1 OD ──┐
1.2 seeds ─► 1.3 h-maxima, 3.2 spots
1.4 propagation, 1.5 membrane ──► compartments
1.6 rules ─┬─► 1.8 scores
1.7 aggregates ┘            ──► 2.4 density, 4.4 QC summaries
2.1 neighbours ──► 2.3 unify
3.1 texture ──► 6.1 features ──► 6.2 classifier
```

## 6. Deliberately out of scope

Object tracking, plate grouping and dose-response statistics, image
alignment and registration, manual object editing, worm and neuron toolkits,
deep-learning inference in the package, GPU, distributed execution, writing
WSI formats, and any diagnostic claim (UR-SCOPE-1, UR-SCOPE-2).

## 7. Open points to settle before phase 0

- Whether a stage can read an earlier stage's raster as a second input (0.4).
- How much of the parameter metadata the operation registry already exposes
  (0.1).
- Which shape measurements the Shape kind already includes (3.5).
- Whether the watershed's marker mode can take an h parameter without a new
  operation (1.3). Answered 2026-12-30: not needed; see 1.3.
