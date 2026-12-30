# Propagation intensity ceiling Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `segment.expand_cells` Propagation growth takes an optional `intensityCeiling`: for the cost only, samples above it count as the ceiling, so dense stain never charges a step while paleness still does.

**Architecture:** Mirror `intensityWeight` end to end (parameter struct, typed setter and getter pair, bag read and recording, descriptor row, validation), add a `ceiling` argument to `detail::propagateLabels` (and the test reference) applied as `min(sample, ceiling)` in the cost term only, and pass it from the operation. Then the document sites.

**Tech Stack:** C++17, GoogleTest via `./run-tests.sh -R`, MSVC locally (GCC/Clang -Werror on CI).

**Spec:** `docs/superpowers/specs/2026-12-30-propagation-intensity-ceiling-design.md`; base rule `2026-12-30-cell-propagation-design.md` §4; seed step `2026-12-30-propagation-seed-step-design.md`.

## Global Constraints

- Branch `feat/propagation-intensity-ceiling` over main cb33890. Filters: `./run-tests.sh -R '^algorithm\.(ExpandCells|PropagateLabels)\.'`, `-R '^workspace\.ExpandCellsStage\.'`, `-R '^algorithm\.ws\.WorkingSetSegment\.'`, `-R 'Catalog|public_headers'`; one run at a time. Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`; no push, merge or branch change.
- Rule: Ĩ = min(I, ceiling) in the cost term only; blocking on the raw sample; ceiling absent = +∞; the seed-step rule stands.
- Key `intensityCeiling`: double, finite; recorded only when set; refused with Distance: "parameter 'intensityCeiling' applies only to Propagation growth"; typed setter refusal "ExpandCellsParameters: parameter 'intensityCeiling' must be finite"; getters `hasIntensityCeiling()`, `intensityCeiling()` (+∞ unset). No `<optional>` in the public header.
- Distance mode and an absent ceiling byte-identical to cb33890 (no existing test edited except to add cases).
- AI-generated code is human-reviewed before merge; say so in reports.

## Review Focus

- Ceiling below every sample: every Ĩ equals the ceiling, the intensity term is 0 everywhere, the result equals weight 0 (octagon). Pinned in Task 1.
- Ceiling with an infinite sample: raw +∞ is non-finite, so the pixel is blocked (not clamped into play). Pinned in Task 1.
- Ceiling with weight 0: accepted, no effect. Pinned in Task 1.
- Bag: `intensityCeiling` present with `growth` absent (Distance) refused with the exact message; recorded parameters carry the ceiling only when set. Pinned in Task 1.
- Working-set declaration unchanged (no new buffer). Stated in Task 1's report.

---

### Task 1: Parameter, helper, wiring, tests

**Files:**
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (~1683 table row; ~1843-1890 setter/getters after the weight's; ~1961 paragraph one sentence; ~2060 refusal list), `src/algorithm/segment/expand_cells.cpp` (~47 struct, ~77 message, ~179 member, ~196 recording, ~377 call, ~565-588 validation, ~625 bag read, ~713-730 setter/getters, descriptor row), `src/algorithm/detail/propagate_labels.hpp/.cpp` (argument after `weight`; validation: NaN or −∞ refused; clamp in the cost), `tests/algorithm/test_propagate_labels.cpp` (reference clamp; new tests; existing calls pass `kInf` for the ceiling), `tests/algorithm/test_expand_cells.cpp`, `tests/workspace/test_expand_cells_stage.cpp`, `tests/algorithm/test_working_set_segment.cpp` (only if its propagation input needs the new argument)

**Interfaces:**
- Produces: `propagateLabels(operationName, seeds, blocked, plane, width, height, weight, ceiling, maximum, labels)`; `ExpandCellsParameters::intensityCeiling(double)`, `hasIntensityCeiling()`, `intensityCeiling()`; bag key `intensityCeiling`.

- [ ] **Step 1: Failing tests.** `PropagateLabels.CeilingClampsDenseStain`: 15×15 plane 1.0, seed at (7,7) with plane 1000, ring at Chebyshev distance 1 at 500, distance 2 at 200; weight 1, maximum 6; ceiling 1.0 → labels equal the run on a flat 1.0 plane; ceiling `kInf` → only the seed and the distance-1 ring? (derive: the step from a 500 pixel to a 200 one costs √(1 + 300²); compute the expected set from the rule) ; also `referenceLabels` with the clamp agrees. `PropagateLabels.CeilingBelowEverySampleIsWeightZero`: plane values 1..9 pattern, ceiling 0 → equals the weight-0 run. `PropagateLabels.CeilingRefusesNaNAndMinusInfinity`. `ExpandCells.PropagationCeilingGrowsASoftDarkNucleusLikeAPaleOne`: radius-4 disc nucleus, plane 1000 on it, 500 on the 1-px ring outside, 200 on the next, 1.0 beyond; `intensityCeiling(1.0)`, weights 1 and 1000, radius 12: cell pixel set equals the pale nucleus's; without the ceiling at weight 1000 the cell is the nucleus plus the ring that costs ≤ 12 (derive). `ExpandCells.PropagationCeilingAtTheGapMovesTheBorderToTheMidline`: the dim-gap layout with `intensityCeiling` at the gap's value → border at the distance midline (closed form from the existing test's geometry); with the ceiling above the cytoplasm → the existing 59/60 border. `ExpandCells.IntensityCeilingRefusedWithDistance`, `IntensityCeilingRejected` (NaN, ±inf), `IntensityCeilingRecordedOnlyWhenSet` (bag round trip; getter pair; +∞ when unset), the moved-from list gains the three calls. Stage: the existing propagation stage test gains a run with `intensityCeiling` in the bag, recorded back by name. `ExpandCells.PropagationCeilingWithInfiniteSampleBlocks`: a +∞ sample outside the nucleus stays blocked with a ceiling set.
- [ ] **Step 2: Run** the filters: the new tests fail to compile or fail.
- [ ] **Step 3: Implement** per the Interfaces and the design; the descriptor row text: "`intensityCeiling`: Propagation only; for the cost, samples above it count as the ceiling, so stain denser than the cytoplasm never charges a step; absent: no ceiling". The `kBytesPerPixel` comment unchanged (no buffer).
- [ ] **Step 4: Run** all four filters: pass.
- [ ] **Step 5: Commit** the files → `feat(algorithm): segment.expand_cells intensityCeiling: dense stain never charges a propagation step`.

### Task 2: Documents

**Files:**
- Modify: `docs/superpowers/specs/2026-12-30-cell-propagation-design.md` §4 (pointer sentence), `docs/superpowers/specs/sds/06-algorithm.md` (§6.2 key row; §6.7 rule, "What the weight decides", test list), `docs/algorithms/cell-propagation.md` (§2 rule; §3 "Choosing the weight" gains "Choosing the ceiling": the cytoplasm's typical plane value, read from `cytoplasm.plane.0.mean` of a distance run; what a ceiling below the cytoplasm does; the soft-edge figures from the bindings' report labelled synthetic; test table), `docs/requirements.md` (UR-SEG-16 acceptance clause), `docs/traceability.md` (rows for the new tests), `docs/roadmap-mcp.md` (row 1.4: mention the ceiling in the done note), `docs/algorithms/cell-expansion.md` (parameter table row)

- [ ] **Step 1:** Each site in its own voice; the header already carries the API doc from Task 1.
- [ ] **Step 2:** `./run-tests.sh -R '^algorithm\.ExpandCells\.'`; `grep -n intensityCeiling` finds each site.
- [ ] **Step 3: Commit** → `docs: intensityCeiling at every statement of the propagation rule; choosing the ceiling`.
