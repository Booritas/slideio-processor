// Requirements: UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-SEG-7, UR-SEG-10, UR-SEG-11
#pragma once

#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <string>

namespace slideio::processor::detail {

/// The most planes a segmenter measures besides plane 0, the one it segments.
/// Its working set is declared for this many: the intensity partials grow with
/// the measured planes.
constexpr int32_t kMaxMeasuredPlanes = 3;

/// Throws InvalidArgumentError "<operation>: measures at most three channels
/// besides the one it segments" when @p inputPlaneCount exceeds
/// 1 + kMaxMeasuredPlanes.
void checkMeasuredPlaneCount(const char* operation, int32_t inputPlaneCount);

/// Reads the `measurements` parameter: MeasurementKind spellings ("Area",
/// "IntensityStdDev", ...) separated by commas, without spaces; a kind may
/// repeat, and an empty text selects nothing. Returns false, leaving
/// @p selection unchanged, when an item is not a spelling (an empty item
/// included).
bool parseMeasurementSelection(const char* text, MeasurementSelection& selection);

/// The `measurements` parameter of @p selection: its kinds' spellings in
/// enumerator order, separated by commas; empty for an empty selection.
std::string formatMeasurementSelection(const MeasurementSelection& selection);

/// How a segmenter reshapes an object's outline when holes are kept: holes of
/// less area than @p minimumHoleAreaPx (square level-0 pixels) are removed, and
/// the rings are simplified to @p simplifyTolerancePx level pixels. Both 0 leave
/// the outline as it is.
struct OutlineRules {
    int64_t minimumHoleAreaPx = 0;
    double simplifyTolerancePx = 0.0;
};

/// What a segmenter does to each of its objects in Operation::finishObject():
/// hole rules, area filters and the selected measurements, applied the same
/// way to an object found whole in one tile and to one merged across seams.
/// Immutable once built, so finish() may run concurrently.
class MeasurementPlan {
public:
    /// @p minimumAreaPx and @p maximumAreaPx bound the object's final area in
    /// square level-0 pixels, inclusive; 0 leaves that side unbounded. With
    /// @p keepHoles false, hole rings are removed. The caller has checked the
    /// values. With @p keepHoles true, @p outline applies in finish().
    MeasurementPlan(const MeasurementSelection& selection, double minimumAreaPx, double maximumAreaPx,
                    bool keepHoles, const OutlineRules& outline = OutlineRules());

    /// Finishes @p record, whose rings are normalised and whose standard
    /// measurements (`area`, `perimeter`, `intensity.<c>.*`) are applied:
    /// - without holes kept, removes the hole rings and recomputes `area` and
    ///   `perimeter` from the outer rings (intensity stays over the object's
    ///   own pixels);
    /// - with holes kept and outline rules set, removes the holes below
    ///   minimumHoleAreaPx, then simplifies every ring with the tolerance
    ///   simplifyTolerancePx * context.levelScale (level-0 pixels), then
    ///   recomputes `area` and `perimeter` from the stored geometry when either
    ///   step changed it; throws InternalError when a tolerance is set and
    ///   context.levelScale is not finite and positive;
    /// - returns false, discarding the object, when its area is outside the
    ///   bounds, or, with holes kept, when its area before simplification (after
    ///   its own hole removal) is below minimumHoleAreaPx (a tissue island inside
    ///   a removed hole is smaller than the hole, so it goes with it, and
    ///   simplification cannot save it);
    /// - sets `centroid.x`, `centroid.y` (area-weighted, unrounded, by the
    ///   shoelace formula in double) and `boundingBox.x`, `.y`, `.width`,
    ///   `.height` when selected, in level-0 pixels;
    /// - sets `compactness` (perimeter / sqrt(area)) and `smoothness` (perimeter /
    ///   the bounding box's perimeter) when `Shape` is selected, dimensionless, from
    ///   the uncalibrated figures after the hole and outline rules; neither is set,
    ///   and a stale value is removed, when the area or the box is 0;
    /// - when context.pixelSizeMicrons is positive, adds each selected
    ///   geometric measurement in micrometres as `<name>.um`, and `area.um2`;
    /// - removes every measurement of a kind not selected, `plane.<i>.mean`
    ///   included when PlaneMean is not, and `intensity.<c>.integrated` and
    ///   `plane.<i>.integrated` when IntensityIntegrated is not (their values
    ///   are the emitter's: see integratedScale()).
    bool finish(ObjectRecord& record, const ObjectFinishContext& context) const;

    /// Whether PlaneMean is selected: the segmenter then measures every plane of
    /// its own input (emitRegions()' planeMeanInput).
    bool planeMean() const noexcept { return planeMean_; }
    /// Whether IntensityIntegrated is selected.
    bool integrated() const noexcept { return integrated_; }
    /// What a segmenter passes to emitRegions() as integratedLevelScale: the
    /// level scale when IntensityIntegrated is selected, else 0.
    double integratedScale(double levelScale) const noexcept { return integrated_ ? levelScale : 0.0; }

private:
    bool area_;
    bool perimeter_;
    bool centroid_;
    bool boundingBox_;
    bool shape_;
    bool mean_;
    bool stddev_;
    bool minimum_;
    bool maximum_;
    bool planeMean_;
    bool integrated_;
    double minimumAreaPx_;
    double maximumAreaPx_;
    bool keepHoles_;
    OutlineRules outline_;
};

} // namespace slideio::processor::detail
