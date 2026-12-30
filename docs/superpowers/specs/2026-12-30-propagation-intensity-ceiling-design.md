# Propagation growth: `intensityCeiling` — short design

Date 2026-12-30. Amends `2026-12-30-cell-propagation-design.md` §4 and the seed-step
amendment (`2026-12-30-propagation-seed-step-design.md`); library main cb33890.

## Intent

The seed-step amendment freed the step out of a detected nucleus pixel. The bindings' example
then measured soft-edged nuclei: a blue nucleus (hematoxylin optical density 0.92 in tissue at
0.051) blurred by one pixel leaves stain outside the detected outline that is still charged, so
at the rule weight 117 (radius 12) its cell has a cytoplasm of 60 pixels against 665 for a brown
one; no weight both grew the cell and stopped it at the gap. On an absorbance plane nuclei are
always the densest thing, so their fall-off is always the largest change in sight. What the mode
should charge is paleness relative to the cytoplasm, not density above it. The user chose a
ceiling over a free collar and over documenting the limit.

## The rule, amended

Let c = `intensityCeiling` (absent: +∞) and Ĩ(p) = min(I(p), c). The step cost is
cost(p → q) = Δd when p is a nucleus pixel, else √(Δd² + (w · (Ĩ(q) − Ĩ(p)))²). Blocking is
unchanged and judged on the raw sample I: a non-nucleus pixel whose sample is not finite is
blocked, whatever c. Everything else in §4 stands: weight 0, the cap R, ties, the halo
2 · size + 2 · R, the working set (the clamp is applied at the step, not stored).

## Parameters

| Key | Type | Default | Range |
|---|---|---|---|
| `intensityCeiling` | double | absent (no clamp) | finite; recorded only when set; refused with `Distance` ("parameter 'intensityCeiling' applies only to Propagation growth") |

Typed API: `ExpandCellsParameters& intensityCeiling(double)` (refuses a non-finite value:
"ExpandCellsParameters: parameter 'intensityCeiling' must be finite"), `bool
hasIntensityCeiling() const`, `double intensityCeiling() const` (+∞ when unset, as the helper
takes it). The helper `detail::propagateLabels` gains a `double ceiling` argument after `weight`
(finite or +∞; −∞ and NaN refused); the brute-force reference applies the same clamp.

## Approaches considered

1. **Ceiling (chosen).** Stain denser than the cytoplasm costs nothing however soft its edge;
   gaps below the ceiling cost as before. No tile dependence: the clamp is a fixed number.
2. A free collar of k pixels around each nucleus. k is a guess per slide and a gap within k pixels
   of a nucleus becomes free to cross.
3. Documenting the limit. The mode would serve only sharp or DAB-only nuclei.
4. A ceiling derived from the tile (median of the cytoplasm). Tile-dependent: rejected.

## What is built

Library: the key, the typed setter and getter pair, bag read and recording, the descriptor row,
the helper argument and reference, the wiring. Tests: `PropagateLabels` a soft-edged dark seed
(1000, 500, 200 outside the seed, cytoplasm 1) with ceiling 1 labels what the flat plane does
and without a ceiling does not; `ExpandCells` a soft-edged dark nucleus with the ceiling at the
cytoplasm's level grows the same cell as a pale one at weights 1 and 1000; a dim gap below the
ceiling still decides the border (the dim-gap test rerun with a ceiling above the cytoplasm gives
the same border; with the ceiling at the gap's level the contrast is 0 and the border moves to the
distance midline, closed form); parameter tests (refused with Distance, non-finite refused,
recorded only when set, getter pair, moved-from); a stage round trip by name; the working-set
input unchanged. Documents: the rule's sites (base design §4, header enum and `makeExpandCells`
paragraph, descriptor, SDS 06 §6.2 key row and §6.7, `cell-propagation.md` §2-§3 with how to
choose the ceiling: the cytoplasm's typical plane value, read from a distance run's
`cytoplasm.plane.0.mean`; UR-SEG-16 acceptance clause; traceability; roadmap row 1.4 note).

Bindings (separate plan amendment): `--cell-intensity-ceiling` in hematoxylin optical density,
optional with propagation, refused with distance; manual §3.4 says how to read it; the soft-edge
test becomes "the ceiling rescues the soft edge".

## Constraints

Distance mode byte-identical; absent ceiling byte-identical to cb33890; `public_headers_abi`
forbids `<optional>` in the header; `-Werror` on GCC/Clang; one build at a time; AI-generated
code human-reviewed before merge.
