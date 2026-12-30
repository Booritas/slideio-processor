# Propagation growth: a step out of a nucleus costs its length — short design

Date 2026-12-30. Amends `2026-12-30-cell-propagation-design.md` §4 (library main a196cce).

## Intent

The IHC example measured the rule on counterstained nuclei: a nucleus at a hematoxylin optical
density of 0.92 in tissue at 0.051 makes the first step out of it cost w · 0.87, so from a
weight of 14 upward (radius 12) a cell is its nucleus plus a rim, while the recommended weight
is 117 and stopping at unstained tissue needs about 135. No weight both leaves the nucleus and
does what the mode is for. The user chose to change the rule rather than document the bound:
a nucleus is a seed, not part of the landscape the path is judged on.

## Approaches considered

1. **A step whose origin is a nucleus pixel costs its length Δd, with no intensity term
   (chosen).** Gaps and borders in the cytoplasm are priced as before, except a gap that touches
   a nucleus, whose crossing costs about half; the nucleus's own stain never blocks growth. Every step still costs at least its length, so the length bound, the
   halo and the tile-invariance argument are untouched.
2. Document the bound w < R / (nucleus − cytoplasm contrast) and leave the rule. Rejected by the
   user: the mode would serve only nuclei without counterstain.
3. Take the intensity of the nucleus's rim or mean as the origin sample. More state, the same
   effect as 1 for a flat cytoplasm, and a worse one where the rim is darker than the body.

## The rule, amended

Step cost: cost(p → q) = √(Δd² + (w · (I(q) − I(p)))²) when p is not a nucleus pixel;
cost(p → q) = Δd when p is a nucleus pixel. Nothing else in §4 changes: non-finite samples,
blocked pixels, seeds at cost 0, least (cost, anchor), the cap R, ties, weight 0, the halo
2 · size + 2 · R, the working set. A step into a nucleus pixel never matters, since nucleus
pixels keep their nucleus. The brute-force reference applies the same rule.

## What is built

- `detail::propagateLabels`: in the relaxation, the intensity difference is 0 when the popped
  pixel is a seed (`seeds[pixel] != -1`); the header comment says so.
- Tests: `PropagateLabels` gets a seed whose sample differs by 1000 from its neighbours and is
  left at cost 1 (and the reference agrees); `ExpandCells` gets a nucleus drawn at a plane value
  far above a flat cytoplasm that grows the same cell as one drawn at the cytoplasm's value at
  weights 0, 1 and 1000; existing expectations that pinned a dark-nucleus cost are re-measured
  and the change in each is explained in the commit (the stage test's discs, the "falls from
  100 at a disc's rim" texture, any other). The reference changes with the helper.
- Documents: design §4 (a sentence and a pointer here), header (`segment.hpp` the enum comment
  and the `makeExpandCells` paragraph), the descriptor strings in `expand_cells.cpp`, SDS 06
  §6.7, `docs/algorithms/cell-propagation.md` §2 and §3 (the weight rule now concerns the
  cytoplasm only; say why the first step is free), `requirements.md` UR-SEG-16 ("never less
  than its length" stays true; add the origin clause), traceability rows for the new tests.

## Constraints

Distance mode untouched; no key changes; no bag change; `-Werror` on GCC/Clang; one build at a
time. AI-generated code, human-reviewed before merge.
