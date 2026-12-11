// Requirements: UR-SEG-11
#pragma once

#include <cstdint>

namespace slideio::processor::detail {

/// Absorbs the small pieces of one object, as segment.refine_objects does
/// before its neck test. @p pieces holds width x height labels, row y at
/// pieces + y * width: 1..K for the pieces, 0 for a pixel in none. While a
/// piece of area below @p minimumAreaPx has a neighbour (a piece 4-adjacent
/// to it), the smallest such piece, ties to the one whose first pixel in
/// row-major order is earlier, joins the neighbour sharing the longest
/// 4-boundary with it (the count of 4-adjacent pixel pairs, one in each),
/// ties to the neighbour whose first pixel is earlier. A piece with no
/// neighbour stays whatever its area. The pieces left are relabelled 1..K' in
/// the order their first pixel is met, and K' is returned. Every choice is
/// made by areas, boundaries and pixel order alone, so the result does not
/// depend on how the image was tiled. Allocates per piece and per pair of
/// neighbouring pixels: at most 288 bytes per pixel, when every pixel is a
/// piece of its own.
int32_t absorbSmallPieces(int32_t* pieces, int64_t width, int64_t height, int64_t minimumAreaPx);

/// The neck test of segment.refine_objects over one object's pieces. @p pieces
/// is as absorbSmallPieces() leaves it; @p distance holds, at the same
/// positions, the exact Euclidean distance transform of the object's own mask.
/// A piece's width is 2 x its largest distance. For every pair of 4-adjacent
/// pieces, the cut length is the smaller of the two counts of pixels of one
/// piece 4-adjacent to a pixel of the other. Passes when every adjacent pair's
/// cut length is at most @p maximumNeckRatio x the narrower width of the two.
/// Passes with fewer than two pieces, when no two pieces touch and when
/// @p maximumNeckRatio is 1 or more (every split accepted). Allocates at most
/// four (piece, piece) entries per pixel of a piece, and two counts per pair.
bool neckTestPasses(const int32_t* pieces, const float* distance, int64_t width, int64_t height,
                    double maximumNeckRatio);

} // namespace slideio::processor::detail
