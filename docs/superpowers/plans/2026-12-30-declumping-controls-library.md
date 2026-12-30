# Declumping Controls Implementation Plan (library documentation)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Close roadmap row 1.3 as covered by the existing controls and record the measured guidance in the algorithm note.

**Architecture:** Documentation only; no code, no SDS or requirements change.

**Tech Stack:** Markdown.

**Spec:** `docs/superpowers/specs/2026-12-30-declumping-controls-design.md`

## Global Constraints

- No source, header, test, SDS or requirements change.
- The condensed table comes from the bindings measurement (`measurement.md`, path given in the dispatch); figures copied, not recomputed.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.

## Review Focus

1. The note must not claim stability on real slides: every figure is from synthetic fixtures and says so.
2. The roadmap's dependency diagram keeps `1.2 seeds ─► 1.3 h-maxima` unchanged; only the row and section 7 change.

---

### Task 1: Algorithm note and roadmap

**Files:**
- Modify: `docs/algorithms/nucleus-seeding.md`, `docs/roadmap-mcp.md` (row 1.3 at line 78; section 7's fourth point)

- [ ] **Step 1: The note.** Append a section "Declumping with smoothing and the marker distance" to `docs/algorithms/nucleus-seeding.md`: the two controls (`pixel.gaussian_blur` sigma; `segment.watershed` `minimumMarkerDistancePx`, and `segment.local_maxima` `minimumDistancePx` for blob seeds) and what each does to the split count; the condensed table from the measurement with the fixture and "synthetic, noise-free" stated; the limits (a pair without a dip; nuclei of very different sizes; a wider distance widens the example's opening); a paragraph "An H-maxima (prominence) control was considered for roadmap 1.3 and not built: it would be a `minimumMarkerProminence` key on the watershed with the prominence flood bounded by `maximumMarkerSpacingPx`; the two existing controls were preferred as long as they stabilise the cases users meet"; pointer to the bindings example's `--blur-sigma-px` and `--marker-distance-um`.
- [ ] **Step 2: The roadmap.** Row 1.3's text gains the status "Covered by existing controls (blur sigma, `minimumMarkerDistancePx`); documented 2026-12-30 in `docs/algorithms/nucleus-seeding.md`, no new operation." Section 7's fourth point ends with "Answered 2026-12-30: not needed; see 1.3." Follow the formatting the other done rows use (read row 1.2).
- [ ] **Step 3: Commit**

```bash
git add docs/algorithms/nucleus-seeding.md docs/roadmap-mcp.md docs/superpowers/specs/2026-12-30-declumping-controls-design.md docs/superpowers/plans/2026-12-30-declumping-controls-library.md
git commit -m "docs: declumping with the blur and the marker distance; roadmap 1.3 covered by existing controls"
```
