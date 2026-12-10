# Shape Measurements Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every segmenter's objects can carry `compactness` and `smoothness`, the two Baatz & Schäpe shape terms, as a selectable `Shape` measurement kind; for `segment.multiresolution` the values equal the merge's own terms.

**Architecture:** One new `MeasurementKind` enumerator, last in the enum. The shared finish step in `measurement_finish.cpp` computes both figures from the area, perimeter and bounding box it already has, after hole and simplification rules, and records them dimensionless or removes them when unselected. No operation changes; no state; no memory declarations.

**Tech Stack:** C++17, GoogleTest, `./build.sh` and `./run-tests.sh -R '<regex>'` (Git Bash; one test run at a time).

**Spec:** `docs/superpowers/specs/2026-12-10-shape-measurements-design.md`

## Global Constraints

- **Branch:** `feat/shape-measurements` from `feat/multiresolution-segmentation` (3d574c4), in `D:/Projects/slideio/slideio-processor`. Leave the untracked `build.log`, `docs/algorithms/` and `tmp/` alone. Nothing is pushed or merged by this plan.
- **Build and test:** `./build.sh` then `./run-tests.sh -R '<regex>'`; never two `./run-tests.sh` at once. A `gtest_discover_tests` JSON failure on `slideio_processor_watershed_model_tests` during `./build.sh` is a known transient: rebuild once.
- **Header lines:** existing files keep their `// Requirements:` line; `test_measurement_finish.cpp` and `test_multiresolution.cpp` already list UR-SEG-5.
- **The kind:** `MeasurementKind::Shape`, value 8, last; spelling `"Shape"`; in `standard()` (all kinds) and in `geometryOnly()`.
- **The names and definitions** (level-0 pixel figures, uncalibrated, both `MeasurementUnit::Dimensionless`, no `.um` variant):
  - `compactness` = `perimeter / sqrt(area)`; 0 when `area <= 0`.
  - `smoothness` = `perimeter / (2 * (box.width + box.height))` with `box = geometry.boundingBox()` (extent of the vertices: `width = maxX - minX`); 0 when `box.width + box.height <= 0`.
  - `perimeter` and `area` are the same values the finish step records for the `Perimeter` and `Area` kinds (after hole removal or simplification), computed from the geometry whether or not those kinds are selected.
- **Messages name parameters, never values.** No new message is introduced.
- **Docs:** requirements become 0.22; the catalog stays at twenty-seven.

## Review Focus

1. An object with zero area (degenerate polygon): both figures record 0, nothing throws (Task 2, `ShapeOfADegenerateObjectIsZero`).
2. `Shape` selected without `Area`, `Perimeter` or `BoundingBox`: the figures are still computed and the other names are absent (Task 2, `ShapeIsComputedWithoutItsInputsSelected`).
3. Calibration present: no `compactness.um`, values unchanged (Task 2, `ShapeIsUncalibrated`).
4. Holes dropped by the plan: the figures follow the recomputed outline (Task 2, `ShapeFollowsHoleRemoval`).
5. A seam-merged multiresolution region: its figures equal the merge's terms as much as a one-tile region's do (Task 3, parity at 64-pixel tiles over a 120 × 80 image).

---

### Task 1: The `Shape` kind

**Files:**
- Modify: `include/slideio/processor/algorithm/measure/measure.hpp:36-45` (enum)
- Modify: `src/algorithm/measure/measure.cpp:15-20` (`kKindCount`, `kGeometryKinds`)
- Modify: `src/algorithm/detail/measurement_finish.cpp:119-123` (`kKindSpellings`)
- Modify: `docs/superpowers/specs/2026-12-10-shape-measurements-design.md` (one line)
- Test: `tests/algorithm/test_measurement_finish.cpp`

**Interfaces:**
- Produces: `MeasurementKind::Shape` (value 8); `parseMeasurementSelection("Shape", s)` true; `formatMeasurementSelection` prints `Shape` last.

- [ ] **Step 1: Write the failing tests**

In `MeasurementSelectionTest.FactoriesAndCounts`: `standard().count()` is 9, the loop runs `k < 9`, `contains(static_cast<MeasurementKind>(9))` is false, `geometryOnly().count()` is 5 and contains `Shape`, `some.addAll().count()` is 9. Add:

```cpp
TEST(MeasurementSelectionTest, ShapeSpellingRoundTrips) {
    MeasurementSelection selection;
    ASSERT_TRUE(detail::parseMeasurementSelection("Shape", selection));
    EXPECT_TRUE(selection.contains(MeasurementKind::Shape));
    EXPECT_EQ(selection.count(), 1);
    EXPECT_EQ(detail::formatMeasurementSelection(MeasurementSelection::standard()),
              "Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape");
}
```

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'MeasurementSelectionTest'`
Expected: FAIL (count 8, `"Shape"` not parsed).

- [ ] **Step 3: Implement**

`measure.hpp`: add `Shape ///< `compactness` and `smoothness`, Baatz & Schäpe's l/√n and l/b over the finished outline, dimensionless.` after `IntensityMax`. `measure.cpp`: `kKindCount = 9`; `kGeometryKinds` adds `Shape`. `measurement_finish.cpp`: `kKindSpellings` gains `"Shape"` last. Design doc: replace "after `BoundingBox` in enumerator order" with "last in enumerator order (value 8), so the existing values are unchanged".

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'MeasurementSelectionTest|MeasurementFinish'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/measure/measure.hpp src/algorithm/measure/measure.cpp src/algorithm/detail/measurement_finish.cpp tests/algorithm/test_measurement_finish.cpp docs/superpowers/specs/2026-12-10-shape-measurements-design.md
git commit -m "feat(measure): MeasurementKind::Shape, spelled Shape, in the standard and geometry selections"
```

---

### Task 2: The finish step records `compactness` and `smoothness`

**Files:**
- Modify: `src/algorithm/detail/measurement_finish.hpp:60-110` (doc of `finish()`, member `shape_`)
- Modify: `src/algorithm/detail/measurement_finish.cpp:168-313` (constructor, `finish()`)
- Test: `tests/algorithm/test_measurement_finish.cpp`

**Interfaces:**
- Consumes: `MeasurementKind::Shape` (Task 1); `Polygon::boundingBox()` (`{minX, minY, maxX - minX, maxY - minY}`), `MeasurementSet::set(name, value, MeasurementUnit::Dimensionless)`, `MeasurementSet::remove(name)`.
- Produces: on `finish()`, with `Shape` selected, `compactness` and `smoothness` set as the Global Constraints define, from the `area` and `perimeter` values `finish()` already holds (lines 260 and 267) and `geometry.boundingBox()` (line 288); with `Shape` unselected, both names removed. Placed after the bounding-box block and before the intensity clean-up.

- [ ] **Step 1: Write the failing tests** (fixtures of the file: `rectangleRecord()` is a 2 × 4 box at (10, 20); `squareWithHoleRecord()` a 6 × 6 box with a 2 × 2 hole; `kHalfMicron` a calibrated context; `has`, `value`, `unit` helpers)

```cpp
TEST(MeasurementFinish, ShapeOfARectangle) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord(); // area 8, perimeter 12, box 2 x 4
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 12.0 / std::sqrt(8.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
    EXPECT_EQ(unit(record, "compactness"), MeasurementUnit::Dimensionless);
    EXPECT_EQ(unit(record, "smoothness"), MeasurementUnit::Dimensionless);
}

TEST(MeasurementFinish, ShapeOfASquareAndABar) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    Polygon square; addBox(square, 0, 0, 10, 10, false);
    ObjectRecord s = recordOf(square);
    ASSERT_TRUE(plan.finish(s, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(s, "compactness"), 4.0);
    EXPECT_DOUBLE_EQ(value(s, "smoothness"), 1.0);
    Polygon bar; addBox(bar, 0, 0, 1, 10, false);
    ObjectRecord b = recordOf(bar);
    ASSERT_TRUE(plan.finish(b, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(b, "compactness"), 22.0 / std::sqrt(10.0));
    EXPECT_DOUBLE_EQ(value(b, "smoothness"), 1.0);
}

TEST(MeasurementFinish, ShapeCountsHoleRingsAndSubtractsHoleArea) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = squareWithHoleRecord(); // perimeter 24 + 8, area 36 - 4
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 32.0 / std::sqrt(32.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 32.0 / 24.0);
}

TEST(MeasurementFinish, ShapeFollowsHoleRemoval) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, false);
    ObjectRecord record = squareWithHoleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 4.0);
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
}

TEST(MeasurementFinish, ShapeIsUncalibrated) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord calibrated = rectangleRecord();
    ObjectRecord plain = rectangleRecord();
    ASSERT_TRUE(plan.finish(calibrated, kHalfMicron));
    ASSERT_TRUE(plan.finish(plain, kUncalibrated));
    EXPECT_EQ(value(calibrated, "compactness"), value(plain, "compactness"));
    EXPECT_EQ(value(calibrated, "smoothness"), value(plain, "smoothness"));
    EXPECT_FALSE(has(calibrated, "compactness.um"));
    EXPECT_FALSE(has(calibrated, "smoothness.um"));
}

TEST(MeasurementFinish, ShapeIsComputedWithoutItsInputsSelected) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Shape);
    const detail::MeasurementPlan plan(selection, 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_EQ(record.measurements().count(), 2);
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 12.0 / std::sqrt(8.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
    EXPECT_FALSE(has(record, "area"));
    EXPECT_FALSE(has(record, "boundingBox.width"));
}

TEST(MeasurementFinish, ShapeUnselectedRecordsNeither) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area);
    const detail::MeasurementPlan plan(selection, 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    record.measurements().set("compactness", 9.0, MeasurementUnit::Dimensionless); // a stale value is removed
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_FALSE(has(record, "compactness"));
    EXPECT_FALSE(has(record, "smoothness"));
}

TEST(MeasurementFinish, ShapeOfADegenerateObjectIsZero) {
    // A polygon whose rings enclose no area under the even-odd rule: an outer ring and
    // a hole on the same box (addRing accepts both; area 16 - 16 = 0, perimeter 32).
    Polygon polygon;
    addBox(polygon, 0, 0, 4, 4, false);
    addBox(polygon, 0, 0, 4, 4, true);
    ObjectRecord record = recordOf(polygon);
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_EQ(value(record, "compactness"), 0.0);
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 32.0 / 16.0);
}
```

Also: `EmptySelectionKeepsNoMeasurement` and `UnselectedNamesAreRemoved` must still pass unchanged (the count 3 there holds because `Shape` is unselected).

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'MeasurementFinish.Shape'`
Expected: FAIL (no `compactness`).

- [ ] **Step 3: Implement**

`measurement_finish.hpp`: member `bool shape_;` after `boundingBox_`; extend the `finish()` doc list with one item: "sets `compactness` (perimeter / √area) and `smoothness` (perimeter / the bounding box's perimeter) when `Shape` is selected, dimensionless, from the uncalibrated figures after the hole and outline rules; 0 for an area or box of 0". `measurement_finish.cpp`: initialise `shape_(selection.contains(MeasurementKind::Shape))`; after the `boundingBox.height` line, compute both doubles from `perimeter`, `area` and `box`, then `set` both with `MeasurementUnit::Dimensionless` when `shape_`, else `remove` both names.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'MeasurementFinish|MeasurementSelectionTest'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail/measurement_finish.hpp src/algorithm/detail/measurement_finish.cpp tests/algorithm/test_measurement_finish.cpp
git commit -m "feat(measure): the finish step records compactness and smoothness for the Shape kind"
```

---

### Task 3: Multiresolution parity and the suite's default-selection assertions

**Files:**
- Modify: `tests/algorithm/test_multiresolution.cpp:654-760` (`referenceRegionSizes`), new test
- Modify: `tests/algorithm/test_connected_components.cpp:290,333` and any other test that enumerates the default selection or counts an object's measurements under it (`./run-tests.sh` finds them)

**Interfaces:**
- Consumes: `detail::RegionNode` (`pixels`, `perimeter`, `minX..maxY`), `ts::runWithAnchors`, `referenceScene()`, `cellKey`, `auxiliary()`, `specOf`, `measurement(record, name)`.
- Produces: `std::vector<detail::RegionNode> referenceRegions(double scale)` (the final regions of the brute-force growth, in any order); `referenceRegionSizes(scale)` becomes a sorted projection of it, so `SuppliedPartitionMatchesThePublishedDefinition` is unchanged.

- [ ] **Step 1: Write the failing test**

```cpp
TEST(Multiresolution, ShapeMeasurementsEqualTheMergeTerms) {
    // The merge evaluates l / sqrt(n) and l / (2 (w + h)) per region in level pixels;
    // the finish step records perimeter / sqrt(area) and perimeter / the box's
    // perimeter from the level-0 rings. At level 0 with holes kept and no
    // simplification they are the same numbers, seam-merged regions included.
    const auto scene = referenceScene();
    ts::AnchorSource cells([](int64_t x, int64_t y) { return cellKey(x, y); });
    for (const double scale : {30.0, 300.0}) {
        SCOPED_TRACE(scale);
        std::vector<std::array<double, 3>> expected;
        for (const detail::RegionNode& r : referenceRegions(scale)) {
            const double n = static_cast<double>(r.pixels);
            const double l = static_cast<double>(r.perimeter);
            const double b = 2.0 * static_cast<double>(r.maxX - r.minX + 1 + r.maxY - r.minY + 1);
            expected.push_back({n, l / std::sqrt(n), l / b});
        }
        std::vector<std::array<double, 3>> got;
        for (const ObjectRecord& o : ts::runWithAnchors(scene, specOf(auxiliary().scale(scale)), 64, cells)) {
            got.push_back({measurement(o, "area"), measurement(o, "compactness"), measurement(o, "smoothness")});
        }
        std::sort(expected.begin(), expected.end());
        std::sort(got.begin(), got.end());
        ASSERT_EQ(got.size(), expected.size());
        for (size_t i = 0; i < got.size(); ++i) {
            EXPECT_EQ(got[i][0], expected[i][0]) << i;
            EXPECT_NEAR(got[i][1], expected[i][1], 1e-9 * expected[i][1]) << i;
            EXPECT_NEAR(got[i][2], expected[i][2], 1e-9 * expected[i][2]) << i;
        }
    }
}
```

- [ ] **Step 2: Run to verify it fails**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution.ShapeMeasurements'`
Expected: FAIL to compile (`referenceRegions` undefined) or no `compactness`.

- [ ] **Step 3: Implement** `referenceRegions(double scale) -> std::vector<detail::RegionNode>`: the loop of `referenceRegionSizes` returning the final `regions` map's values; `referenceRegionSizes` calls it and returns the sorted `pixels`. Then run the whole suite and update every assertion that enumerates the default selection or counts measurements under it; known: `test_connected_components.cpp:290` (20 becomes 22) and `:333` (the spelling list gains `,Shape`). An assertion under an explicit selection without `Shape` is untouched.

- [ ] **Step 4: Run the suite**

Run: `./build.sh && ./run-tests.sh`
Expected: every test passes (the usual 5 skipped).

- [ ] **Step 5: Commit**

```bash
git add tests/algorithm/test_multiresolution.cpp tests/algorithm/test_connected_components.cpp
git commit -m "test(algorithm): segment.multiresolution's compactness and smoothness equal the merge's terms; default selection lists Shape"
```

(Add any other test file Step 3 changed to the `git add`.)

---

### Task 4: Documentation

**Files:**
- Modify: `docs/requirements.md:7-8` (version 0.22, date 2026-12-10), `:11` (a new "Changes in 0.22" paragraph before the 0.21 one), `:573-577` (UR-SEG-5)
- Modify: `docs/superpowers/specs/sds/06-algorithm.md:2178-2181` (enum listing), `:2232-2236` (table row), near `:2005` (one sentence in §6.7)
- Modify: `docs/superpowers/specs/sds/08-class-diagrams.md:2107-2116` (enumerator)
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` near `:1636` (one sentence)
- Modify: `docs/traceability.md:425-426` (UR-SEG-5 rows gain the new test names)
- Modify: `docs/superpowers/specs/2026-12-10-shape-measurements-design.md` (an "As built" paragraph: the bindings' docs list no spellings, so nothing changes there, and anything else that deviated)

**Interfaces:** none; prose only.

- [ ] **Step 1: Requirements.** Version 0.22 (draft), date 2026-12-10. "Changes in 0.22" paragraph: UR-SEG-5 gains two dimensionless shape figures, `compactness` (perimeter / √area) and `smoothness` (perimeter / bounding-box perimeter), the Baatz & Schäpe terms `segment.multiresolution` merges by, recorded by every segmenter under the `Shape` kind (SDS `06-algorithm.md` §6.8; design `superpowers/specs/2026-12-10-shape-measurements-design.md`); an amendment, not a new requirement. UR-SEG-5's text: "..., per-channel intensity statistics (mean, standard deviation, min, max), and two dimensionless shape figures, compactness and smoothness."

- [ ] **Step 2: SDS.** 06 §6.8: `Shape` in the enum listing, `geometryOnly()` comment adds it; table row `| `Shape` | `compactness` (perimeter / √area), `smoothness` (perimeter / the box's perimeter) | `Dimensionless` |`, and after the table: no `.um` variant. 06 §6.7, by the sentence at line 2005 on the weights: "The two shape terms are what the `Shape` kind records on the finished objects, and for this operation, which keeps holes and does not simplify, the recorded values equal the merge's own, the level scale cancelling." 08: `Shape` under `IntensityMax`.

- [ ] **Step 3: Public header.** `segment.hpp` near line 1636, in `segment.multiresolution`'s documentation: one sentence, as in SDS 06 §6.7.

- [ ] **Step 4: Traceability.** Append the new test names to the UR-SEG-5 rows for `test_measurement_finish.cpp` and `test_multiresolution.cpp`, in the rows' existing format.

- [ ] **Step 5: Build** (`./build.sh`; the header changed) and run `./run-tests.sh -R 'MeasurementFinish|Multiresolution'`. Expected: pass.

- [ ] **Step 6: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md include/slideio/processor/algorithm/segment/segment.hpp docs/traceability.md docs/superpowers/specs/2026-12-10-shape-measurements-design.md
git commit -m "docs: the Shape measurement kind in requirements 0.22, SDS 06/08 and segment.multiresolution's header"
```

---

## Follow-ups (not in this plan)

- Python bindings: the `measurements` string already accepts `Shape`; mention the two names in the bindings' measurement docs and example output after this branch is pinned there.
- Viewer: show `compactness` and `smoothness` in the object inspector once the pin advances.
