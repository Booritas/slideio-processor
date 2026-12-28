// Requirements: UR-SEG-14
#pragma once

/**
 * @file measure_intensity.hpp
 * @brief `measure.intensity`: measures the chain's planes under the objects of
 * another layer, and asserts the results on those objects.
 *
 * The objects reach the operation as a bound raster of their anchors
 * (StageDefinition::readsLayerAsRaster() with
 * LayerRasterContent::ObjectAnchor); nothing is written to their layer but the
 * asserted measurements.
 */

#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct MeasureIntensityParametersAccess;
} // namespace detail

/**
 * @brief The parameters of `measure.intensity` (makeMeasureIntensity()).
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `objects` | string | required | the binding of the measured layer's anchor raster, not empty |
 * | `measurements` | string | `IntensityMean,IntensityStdDev,IntensityMin,IntensityMax` | those kinds, `PlaneMean` and `IntensityIntegrated`, separated by commas, without spaces |
 * | `maximumObjectSizePx` | int | 256 | 1 to 4096 |
 * | `prefix` | string | `""`: none | |
 *
 * The size is in pixels at the run's analysis level.
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS MeasureIntensityParameters {
public:
    /**
     * @brief Creates the default parameters: no object binding (which
     * makeMeasureIntensity() refuses), the four intensity kinds, objects of up
     * to 256 pixels, no prefix.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters(const MeasureIntensityParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters(MeasureIntensityParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& operator=(const MeasureIntensityParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& operator=(MeasureIntensityParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    ~MeasureIntensityParameters();

    /**
     * @brief Names the bound raster of the measured objects: the `Int64`
     * LayerRasterContent::ObjectAnchor raster of their layer, bound with that
     * layer.
     * @param bindingName The binding's name, UTF-8; not null; copied; checked
     * by makeMeasureIntensity(): not empty.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& objects(const char* bindingName);
    /**
     * @brief Selects the measurements asserted on each object.
     * @param selection The kinds; copied; checked by makeMeasureIntensity():
     * no geometric kind (Area, Perimeter, Centroid, BoundingBox, Shape).
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Sets the largest object extent, in level pixels: the operation's
     * halo is one pixel more on every side.
     *
     * Choose it at least the largest object's extent; an object with parts
     * farther apart than it, or whose halo-side pixels lie under a smaller id,
     * is measured over the visible pixels within the halo and not counted
     * truncated (makeMeasureIntensity()).
     * @param size The size; checked by makeMeasureIntensity(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& maximumObjectSizePx(int32_t size);
    /**
     * @brief Sets the text put before every measurement name, followed by a
     * dot, so one layer can be measured over two chains: `dab` gives
     * `dab.intensity.0.mean`. One dot at the end of the text is taken as that
     * dot, so `dab.` names the same.
     * @param text The prefix, UTF-8; not null; copied; empty, the default, for
     * none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p text is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-14
     */
    MeasureIntensityParameters& prefix(const char* text);

private:
    friend struct detail::MeasureIntensityParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `measure.intensity`: Joint over any number of planes of one
 * type, every input type, halo `maximumObjectSizePx + 1` on every side; the
 * output is the input, byte for byte.
 *
 * The objects are read from the `Int64` anchor raster bound under `objects`:
 * each pixel holds the packed level-0 anchor of the object covering it, or -1.
 * Where objects overlap the raster holds one of them, the one with the smallest
 * id, so no pixel counts twice. Per tile, over its halo rect:
 * - **Ownership.** An object is measured by the tile holding its anchor, when
 *   the run's restriction admits that anchor (OperationContext::admitsAnchor()).
 *   An anchor on or beyond the level's right or bottom edge is judged at the
 *   level's last column or row.
 * - **Truncation.** An owned object with a pixel on a side of the halo rect that
 *   lies inside the level may continue beyond it: it is counted
 *   (OperationContext::countTruncatedObjects()) and nothing is asserted on it.
 *   Choose `maximumObjectSizePx` at least the largest object's extent: an
 *   object with parts farther apart than it, or whose halo-side pixels lie
 *   under a smaller id, is measured over the visible pixels within the halo and
 *   not counted truncated, as the raster does not show that it continues.
 * - **Measurement.** Over the object's pixels inside the level, for each input
 *   plane p, counted from 0 in the chain and not by scene channel:
 *   `intensity.<p>.mean`, `.stddev` (the population deviation), `.min` and
 *   `.max`, and `plane.<p>.mean` for MeasurementKind::PlaneMean, in
 *   MeasurementUnit::Intensity, each after `<prefix>.` when a prefix is set.
 *   With MeasurementKind::IntensityIntegrated also `intensity.<p>.integrated`,
 *   the sum of the samples times the level scale squared, and with PlaneMean as
 *   well `plane.<p>.integrated`.
 *   NaN samples are skipped; a plane without a sample yields nothing, and a
 *   figure that is not finite (from infinite samples) is left out.
 *
 * The figures go to OperationContext::annotationSink(), on the objects of the
 * layer the raster was bound with; a run without that sink asserts nothing.
 * When a later operation of the chain has a halo (a second `measure.intensity`,
 * say), neighbouring tiles evaluate this one over overlapping rects, so an
 * object may be asserted more than once. The values are the same, which
 * AnnotationWriter takes as one claim, except on an object larger than
 * `maximumObjectSizePx` that is measured in part, as above: its values may
 * differ, and AnnotationWriter then refuses the second. The truncated count may
 * be higher too.
 *
 * The first tile fails with InvalidArgumentError when nothing is bound under
 * `objects`, when it was bound without a layer, and when it is not one `Int64`
 * plane.
 * @param parameters The parameters; not moved-from.
 * @return The operation.
 * @throws InvalidArgumentError When a value is outside its range, or
 * `measurements` selects a geometric kind; the message names it.
 * @throws std::bad_alloc When allocation fails.
 * @par Thread-safety
 * Safe to call concurrently; the operation's apply() may run concurrently.
 * @par Requirements
 * UR-SEG-14
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeMeasureIntensity(const MeasureIntensityParameters& parameters);

} // namespace slideio::processor
