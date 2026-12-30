# Declumping with the existing controls (roadmap 1.3) — short design

Date 2026-12-30. Two repos: the library (documentation only) and the bindings (example options).

## Intent

Roadmap row 1.3 asks for stable declumping of touching nuclei, "CellProfiler's declump by
intensity", and names H-maxima marker control as the means. The user chose not to add a
prominence control: `segment.watershed` already offers the two controls that decide how many
markers a clump gets, the smoothing before the flood (`pixel.gaussian_blur` sigma) and the
marker suppression distance (`minimumMarkerDistancePx`), and the nucleus example fixes both
from the nucleus diameter without exposing them. This work exposes them, measures what they do,
and closes row 1.3 as covered by existing controls.

## Approaches considered

1. A `minimumMarkerProminence` key on `segment.watershed`: an h-maxima test bounded by the
   marker spacing. Exact per tile, default off. Rejected by the user for now: new library
   surface for a control the existing two already approximate.
2. A `pixel.h_maxima` operation with a geodesic cap as its halo. More machinery than 1.
3. **Smoothing plus the suppression distance, exposed and measured (chosen).** No library
   code; the controls exist, and their effect on the split count is documented with numbers.

## What is built

**Bindings** (`examples/nucleus_segmentation.py`, manual, tests):

- `--blur-sigma-px FLOAT`, default 1.0, the value of today's `BLUR_SIGMA`; must be > 0. It is
  the sigma of every `pixel.gaussian_blur` the example adds (the chain head in both seed
  modes). In pixels, as today, so the default output is byte-identical at every pixel size.
- `--marker-distance-um FLOAT`, default none → today's rule `max(1, int(0.6 * radius))` in
  pixels; given, `max(1, int(value / pixel_um))`; must be > 0. It sets
  `minimumMarkerDistancePx` of the watershed in both modes, `minimumDistancePx` of
  `segment.local_maxima` with `--seeds blob`, and, as today, the distance-mode opening radius
  `max(ceil(marker_floor), marker_distance + 1)` and the blob seeds stage's halo. The manual
  says so: a wider distance also widens the opening, so narrow nuclei may drop out of the
  mask. The refinement stage's own marker distance (0.4 r) is untouched.
- Both options are accepted in both seed modes and recorded in the pipeline file through the
  stage definitions, so a workspace rerun with a changed value re-runs (existing behaviour).
- Printed `tile:` line and halos follow the new values through the existing formulas.
- Manual: a new "Declumping" subsection under the seeding section: what each control does to
  the split count, the measured table (below), the coupling with the opening radius, and how
  to choose (start from the defaults; raise the blur one step when a nucleus is cut in two;
  raise the distance a little when one nucleus still gives two objects, knowing it also widens the opening, which removes nuclei narrower than about twice the distance; lower it when touching nuclei with a neck between them stay one object; neither helps a pair with no dip, which
  is `--seeds blob`'s or `--refine`'s case).
- Tests: defaults unchanged (both modes' definitions equal to today's); each option changes
  the matching parameters in the definitions (watershed, local_maxima, opening radius,
  halos); refusals (0 and negative, non-finite); end to end on `touching_slide`: one value
  of each option that changes the object count from the default, and the pipeline file
  carrying the new value.

**Measurement** (part of the bindings work, a throwaway script in the scratchpad): on the
existing synthetic fixtures (`touching_slide`: the plateau with two domes and the touching
pair; the eight single-dome controls) run the example at blur sigma 0.5, 1, 2, 3 px and marker
distance 0.4, 0.6, 0.8, 1.0 × radius in both seed modes, and record the object count and the
dropped pixels. The table goes into the manual and, condensed, into the library's guidance
note. Values are stated as measured; no claim is made about real slides.

**Library** (documentation only):

- `docs/algorithms/nucleus-seeding.md`: a section "Declumping with smoothing and the marker
  distance": the two controls, the condensed table, the limits (a pair without a dip; nuclei
  of very different sizes), and the pointer to the example's options. It records that an
  H-maxima control was considered and not built, with the one-paragraph reason, so the
  decision is findable.
- `docs/roadmap-mcp.md`: row 1.3 status "covered by existing controls (blur sigma,
  minimumMarkerDistancePx); documented 2026-12-30, no new operation"; section 7's fourth open
  point answered "no: not needed; see 1.3". The dependency line `1.2 seeds ─► 1.3 h-maxima`
  keeps its text.
- SDS 06: no change (no behaviour changes). requirements.md: no change.

## Non-goals

A prominence control (may return as a later row if the measurements show the two controls
cannot stabilise a case users hit); changing any default; changes to the refinement stage.

## Left to the builder

Exact phrasing of the option help; the fixture values the end-to-end tests pin (taken from
the measurement); where the measurement script's output table is formatted.
