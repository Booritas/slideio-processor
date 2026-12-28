// Requirements: UR-SEG-5, UR-SEG-11
#pragma once

// The MeasurementKind enumerators' spellings and count, in one place: the count
// gates MeasurementSelection (measure.cpp) and the spellings its text form
// (measurement_finish.cpp). Adding a kind means appending its enumerator to the
// enum, its spelling here, and naming it in the static_assert below, which
// refuses a table that is out of step with the enum.

#include <slideio/processor/algorithm/measure/measure.hpp>

#include <cstdint>

namespace slideio::processor::detail {

/// The spellings of the MeasurementKind enumerators, by value.
inline constexpr const char* const kMeasurementKindSpellings[] = {
    "Area",         "Perimeter",    "Centroid",     "BoundingBox", "IntensityMean",
    "IntensityStdDev", "IntensityMin", "IntensityMax", "Shape",
    "PlaneMean",    "IntensityIntegrated"};

/// The number of MeasurementKind enumerators.
inline constexpr int32_t kMeasurementKindCount =
    static_cast<int32_t>(sizeof(kMeasurementKindSpellings) / sizeof(kMeasurementKindSpellings[0]));

static_assert(kMeasurementKindCount == static_cast<int32_t>(MeasurementKind::IntensityIntegrated) + 1,
              "kMeasurementKindSpellings lists one spelling per MeasurementKind enumerator, the last one named here");

} // namespace slideio::processor::detail
