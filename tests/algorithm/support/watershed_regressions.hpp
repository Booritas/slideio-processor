// Requirements: UR-SEG-8, UR-QA-2, UR-QA-3
#pragma once

// The random inputs the watershed invariance harness (test_watershed_model.cpp)
// keeps as named regression tests, stored as literal data so that they do not
// depend on any random number generator. Each was captured once from the
// harness's generator as it stood when the input was found: the plain Drop rule
// (design step 4) found seeds 1, 8, 13, 14, 22, 26 and 188 tile-dependent;
// bounded claims at Drop's old halo of 2 * spacing + 1 left seeds 176, 433,
// 695, 1496 and 3235 tile-dependent. That generator drew through the standard
// library's distributions, whose output differs between standard libraries, so
// those seeds no longer name these inputs; the data here is the input.

#include <cstddef>
#include <cstdint>

namespace slideio::processor::testing_support {

/// `count` consecutive pixels, in row-major order, with sample value `value`.
struct ValueRun {
    double value;
    int32_t count;
};

/// The anchor value at pixel index `index` (row-major); every pixel not listed
/// has no anchor (-1).
struct AnchorEntry {
    int64_t index;
    int64_t value;
};

/// One captured input: what the harness's Input held, less its tiled runs,
/// which follow from the spacing.
struct WatershedRegressionInput {
    int32_t seed;          ///< The seed it was generated from, which names it.
    const char* generator; ///< The generator that painted it ("distance/small", ...).
    int64_t width;
    int64_t height;
    bool byteSamples;      ///< Byte samples; else Float32.
    int64_t spacing;       ///< maximumMarkerSpacingPx
    int64_t markerDistance; ///< minimumMarkerDistancePx
    bool hasFloor;         ///< minimumMarkerValue set
    double floor;          ///< its value, when hasFloor
    bool auxiliary;        ///< AuxiliaryRaster markers from `anchors`; else LocalMaxima
    int64_t feature;       ///< the generator's largest feature size; 0: up to half the level
    const ValueRun* values; ///< width * height samples, run-length coded, each exactly a sample value
    size_t valueRuns;
    const AnchorEntry* anchors; ///< with auxiliary markers, the anchored pixels (possibly none)
    size_t anchorCount;
};

/// The captured input of @p seed, or nullptr when none was captured.
const WatershedRegressionInput* watershedRegressionInput(int32_t seed);

} // namespace slideio::processor::testing_support
