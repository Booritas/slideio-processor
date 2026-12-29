# Region scores (`object.score`)

This document describes how slideio-processor scores a region from the classes of
the cells it holds: which cells count, what the positivity, the H-score and the
Allred score are, and what is withheld when there are too few cells.

| | |
|---|---|
| Rule name | `object.score` |
| Implementation | [src/workspace/rules/score.cpp](../../src/workspace/rules/score.cpp) (rule), [src/reporting/scores.cpp](../../src/reporting/scores.cpp) (arithmetic) |
| Public API | `ScoreSummary`, `scoreSummary()` in [include/slideio/processor/reporting/scores.hpp](../../include/slideio/processor/reporting/scores.hpp); `Workspace::scoreSummary`; `StageDefinition::objectRule` for the rule |
| Requirements | UR-CLS-2 |

## 1. Purpose

A pathologist reads a stained marker as a figure over the cells of a region: the
share of positive cells, the H-score or the Allred score. `object.score` computes
these for every region of a layer and stores them on the region. `scoreSummary`
computes the same figures for any selection of cells in one call, for example the
slide total. Both use one implementation of the arithmetic,
`ScoreSummary::fromCounts`.

The inputs are a layer of cells and a stage that has asserted a class on each of
them. Scoring reads no pixels.

## 2. Classes

The class of a cell is a **bin index**, held in a measurement that a named stage
asserted. The measurement is `class` unless the parameter `classMeasurement` names
another.

`object.threshold_classes` is the usual producer. It bins a measurement by
ascending cut-offs, so `n` cut-offs give `n + 1` bins. A value on a cut-off is in
the upper bin. Scoring needs 2 bins (negative and positive) or 4 bins (the grades
0, 1+, 2+ and 3+). Its `source` parameter says whose measurement it bins: empty
for the value the cell's producer wrote, or a stage name for the value that stage
asserted.

Only the value the named classifying stage asserted is read. A value of the same
name from another stage, or from the cell's producer, is ignored.

A class value `v` is in bin `b` when `b <= v < b + 1`, so 1.5 is in bin 1.

## 3. Which cells a region scores

A region scores the cells of the cell layer whose **anchor pixel** lies inside the
region's outline. The pixel's centre is tested by the even-odd rule.

- A cell whose anchor lies in a hole of the region is not the region's.
- An anchor on an edge shared by two regions belongs to exactly one of them.
- A cell inside a region nested in another is counted by both.
- The rest of the cell may lie outside the region.

Only cells and assertions of complete stages are read
(`StageVisibility::CompletedOnly`). The filters of the stage's selection describe
regions and do not carry over to the cells.

## 4. The figures

Let `n_b` be the number of classified cells in bin `b`, `N` their sum, and
`positive` the sum of `n_b` over the bins from `positiveFrom` up. `positiveFrom`
is at least 1 and below the number of bins.

| Figure | Definition | Range | Bins |
|---|---|---|---|
| cells | `N` | 0 up | 2 or 4 |
| unclassified | cells without a bin | 0 up | 2 or 4 |
| positive | cells in bins `positiveFrom` and above | 0 to `N` | 2 or 4 |
| positivity | `positive / N` | 0 to 1 | 2 or 4 |
| H-score | sum of `b * 100 * n_b / N` | 0 to 300 | 4 |
| Allred | proportion score + intensity score | 0 to 8 | 4 |

### 4.1 H-score

The H-score weights each cell by its intensity grade: 0 when every cell is in bin
0, and 300 when every cell is 3+. It follows McCarty KS Jr, Miller LS, Cox EB,
Konrath J, McCarty KS Sr. *Estrogen receptor analyses: correlation of biochemical
and immunohistochemical methods using monoclonal antireceptor antibodies.* Arch
Pathol Lab Med 1985;109:716–721. It counts every bin above 0, whatever
`positiveFrom` says.

### 4.2 Allred score

The Allred score follows Allred DC, Harvey JM, Berardo M, Clark GM. *Prognostic
and predictive factors in breast cancer by immunohistochemical analysis.* Mod
Pathol 1998;11:155–168. It is the sum of a proportion score and an intensity
score.

The proportion score is tested in this order. The comparisons are made in
integers, so no rounding decides a boundary.

| Proportion score | Positive cells | Condition |
|---|---|---|
| 0 | none | `positive == 0` |
| 1 | under 1/100 | `100 * positive < N` |
| 2 | 1/100 to 1/10 | `10 * positive <= N` |
| 3 | over 1/10 to 1/3 | `3 * positive <= N` |
| 4 | over 1/3 to 2/3 | `3 * positive <= 2 * N` |
| 5 | over 2/3 | otherwise |

Exactly one third of the cells positive scores 3, and exactly two thirds scores 4.

The intensity score is 0 when there is no positive cell. Otherwise it is the mean
bin of the positive cells, **rounded half up** and clamped to 1 to 3. A mean bin
of 1.5 scores 2.

**Caveat.** The published intensity score is a reader's estimate of the average
staining intensity of the positive cells. The intensity score computed here from
binned cells is this library's definition, not the published one. It depends on
the cut-offs of the classifier.

## 5. Minimum cells, unclassified cells and out-of-range classes

A cell is **unclassified** when the named stage asserted no value on it, or a
value below 0 or at or above the number of bins. Unclassified cells are reported
and are not part of `N`. A value that is not a finite number cannot be stored, so
it does not arise.

`minimumCells` (default 1) is the smallest `N` that is scored. A region below it
gets `cells` and `unclassified` only, and counts as skipped. In a `ScoreSummary`,
`positive` is still a number while the other scores are not. `scoreSummary` uses a
minimum of 1.

With `minimumCells` 0, a region without a classified cell gets `cells`,
`unclassified` and `positive`. It has no positivity, H-score or Allred, because
there is no ratio. With 2 bins there is no H-score and no Allred.

A region with classified cells and no positive one has positivity 0, H-score 0
when no cell is above bin 0, and Allred 0.

The rule writes each figure on the region as a dimensionless measurement named
`<prefix>.<figure>`: `cells`, `unclassified`, `positive`, `positivity`,
`h_score`, `allred`. Two score stages with different prefixes can score the same
regions.

## 6. The slide total

`scoreSummary(store, cells, classes, bins, positiveFrom)` scores any selection of
cells: the whole layer, a region of interest, a polygon or a label. It runs one
aggregate query with a histogram over the class measurement, restricted to the
value the stage `classes` asserted (`AggregateQuery::assertedBy`). It gives the
same figures as a region that holds exactly the selected cells, when the rule's
`minimumCells` is its default of 1.

The value is read under the selection's visibility. While the classifier is still
running it is invisible under `CompletedOnly`, so every cell is unclassified and
no error says so. `IncludeInFlight` reads what the classifier has committed.

`Workspace::scoreSummary(cells, classes, bins, positiveFrom)` gives the same
summary and first checks the classifier, as the rule does (section 7). When
`classes` runs `object.threshold_classes`, a `bins` other than its number of
cut-offs plus one, or a `classMeasurement` other than `class`, is refused. The free
function takes a store and cannot check this.

`ScoreSummary::toJson` writes the figures; the keys are listed in SDS 07 §7.7a.
The summary also names the classifier stage and the class measurement it read,
as `classifier()` and `classMeasurement()` and as JSON keys of the same names.

## 7. Staleness and traceability

The stage record holds the rule and its parameters, among them the cell layer,
the classifier, the bins and the prefix.

The stage names the cell layer with `readsLayer` and the classifier with
`dependsOn`, and the rule refuses a stage that does not. Both therefore lie on
staleness edges. The scores go stale when the cells are produced again, when the
classifier runs again or when the parameters change. Running the score stage again
discards its earlier figures and keeps the regions.

When the classifier is `object.threshold_classes`, a `bins` other than its number
of cut-offs plus one is refused before the run. The bins of a classifier that runs
another rule are not checked.

## References

- McCarty, K. S. Jr, Miller, L. S., Cox, E. B., Konrath, J. and McCarty, K. S. Sr,
  "Estrogen receptor analyses: correlation of biochemical and immunohistochemical
  methods using monoclonal antireceptor antibodies", *Arch Pathol Lab Med*
  109:716–721 (1985).
- Allred, D. C., Harvey, J. M., Berardo, M. and Clark, G. M., "Prognostic and
  predictive factors in breast cancer by immunohistochemical analysis", *Mod
  Pathol* 11:155–168 (1998).
- SDS `06-algorithm.md` §6.11, `07-reporting.md` §7.7a, `03-storage.md` §3.13.
- Design: `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.4.
