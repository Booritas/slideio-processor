// Requirements: UR-SEG-21, UR-SEG-14
#pragma once

/**
 * @file measure_spots.hpp
 * @brief `measure.spots`: counts the spots of each of the chain's planes under
 * the objects of another layer, and asserts the results on those objects.
 *
 * The objects reach the operation as those of `measure.intensity` do, as a
 * bound raster of their anchors (StageDefinition::readsLayerAsRaster() with
 * LayerRasterContent::ObjectAnchor); nothing is written to their layer but the
 * asserted measurements.
 */

#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct MeasureSpotsParametersAccess;
} // namespace detail

/**
 * @brief The parameters of `measure.spots` (makeMeasureSpots()).
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `objects` | string | required | the binding of the measured layer's anchor raster, not empty |
 * | `sigmaMinPx` | double | 2.0 | finite, at least 0.5 |
 * | `sigmaMaxPx` | double | 2.0 | finite, at least `sigmaMinPx`, equal to it when `scales` is 1, its kernel at most 1025 samples |
 * | `scales` | int | 1 | 1 to 16 |
 * | `polarity` | string | `Bright` | `Bright` or `Dark` |
 * | `minimumDistancePx` | int | 5 | 1 to 4096 |
 * | `minimumValue` | double | 0.0 | finite |
 * | `ratios` | string | `""`: none | pairs `p/q` of plane indices from 0, `p` not `q`, no pair twice, separated by commas without spaces; leading zeros are accepted and compared by value (`0/1,00/1` is a repeated pair); each index below the input's plane count, checked at the first tile |
 * | `maximumObjectSizePx` | int | 256 | 1 to 4096 |
 * | `prefix` | string | `""`: none | |
 *
 * The scales, the distance and the size are in pixels at the run's analysis
 * level. A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-21
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS MeasureSpotsParameters {
public:
    /**
     * @brief Creates the default parameters: no object binding (which
     * makeMeasureSpots() refuses), bright dots at the one scale 2 pixels, a
     * distance of 5 pixels, a floor of 0, no ratio, objects of up to 256
     * pixels, no prefix.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters(const MeasureSpotsParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters(MeasureSpotsParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& operator=(const MeasureSpotsParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& operator=(MeasureSpotsParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    ~MeasureSpotsParameters();

    /**
     * @brief Names the bound raster of the measured objects: the `Int64`
     * LayerRasterContent::ObjectAnchor raster of their layer, bound with that
     * layer.
     * @param bindingName The binding's name, UTF-8; not null; copied; checked
     * by makeMeasureSpots(): not empty.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& objects(const char* bindingName);
    /**
     * @brief Sets the smallest scale of the response, in level pixels.
     * @param sigma The scale, as `pixel.blob_response` takes it; checked by
     * makeMeasureSpots(): finite, at least 0.5.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& sigmaMinPx(double sigma);
    /**
     * @brief Sets the largest scale of the response, in level pixels.
     * @param sigma The scale, as `pixel.blob_response` takes it; checked by
     * makeMeasureSpots(): finite, at least the smallest scale, equal to it when
     * there is one scale, and with a kernel of at most 1025 samples.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& sigmaMaxPx(double sigma);
    /**
     * @brief Sets the number of scales, spaced geometrically from the
     * smallest to the largest.
     * @param count The number; checked by makeMeasureSpots(): 1 to 16.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& scales(int32_t count);
    /**
     * @brief Selects which dots are counted.
     * @param polarity Dots brighter or darker than their surroundings; checked by
     * makeMeasureSpots().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& polarity(BlobPolarity polarity);
    /**
     * @brief Sets the distance, in level pixels along each axis, within which
     * only the pixel of the highest response is a spot.
     * @param distancePx The distance; checked by makeMeasureSpots(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& minimumDistancePx(int32_t distancePx);
    /**
     * @brief Sets the response a spot must be above.
     * @param value The floor, in units of the response and not of the samples;
     * checked by makeMeasureSpots(): finite.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& minimumValue(double value);
    /**
     * @brief Names the pairs of planes whose count ratios are asserted: `0/1`
     * gives the spots of plane 0 over those of plane 1, `spots.ratio.0.1`.
     * @param list Pairs `p/q` of plane indices, separated by commas, without
     * spaces; not null; copied; empty, the default, for none. Checked by
     * makeMeasureSpots(): decimal indices from 0, two different ones in a pair,
     * no pair twice; leading zeros are accepted and indices compared by value,
     * so `0/1,00/1` is a repeated pair; and by the first tile: each index names
     * an input plane.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p list is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& ratios(const char* list);
    /**
     * @brief Sets the largest object extent, in level pixels.
     *
     * Choose it at least the largest object's extent: an object with a pixel
     * more than it beyond the measuring tile is skipped and counted truncated;
     * one with parts farther apart than it, or whose pixels there lie under a
     * smaller id, is measured over the visible pixels and not counted truncated
     * (makeMeasureSpots()).
     * @param size The size; checked by makeMeasureSpots(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& maximumObjectSizePx(int32_t size);
    /**
     * @brief Sets the text put before every measurement name, followed by a
     * dot, so one layer can be measured over two chains: `fish` gives
     * `fish.spots.0.count`. One dot at the end of the text is taken as that
     * dot, so `fish.` names the same.
     * @param text The prefix, UTF-8; not null; copied; empty, the default, for
     * none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p text is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-21
     */
    MeasureSpotsParameters& prefix(const char* text);

private:
    friend struct detail::MeasureSpotsParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `measure.spots`: Joint over any number of planes of one type,
 * every input type except `Int64` and `UInt64`, halo `maximumObjectSizePx + 1 +
 * minimumDistancePx + ceil(3 * sigmaMaxPx)` on every side; the output is the
 * input, byte for byte.
 *
 * The spots of a plane are the pixels of which `segment.local_maxima` makes
 * objects on plane 0 of `pixel.blob_response`, run on that plane with the same
 * parameters: the response is rounded to `Float32` unless the plane is
 * `Float64`; a spot comes first within `minimumDistancePx` along each axis, by
 * response and then by row and column, pixels beyond the level not counting; and
 * its response is above `minimumValue`. A spot belongs to the object whose
 * anchor the raster holds at its pixel, and to none where there is no anchor.
 *
 * The anchor raster bound under `objects` and which tile measures an object are
 * as for makeMeasureIntensity(). An object with a pixel more than
 * `maximumObjectSizePx` beyond that tile, and not at the level's edge, is skipped
 * and counted truncated. The figures of an object within `maximumObjectSizePx` do
 * not change with the tile size.
 *
 * For each input plane p, counted from 0 in the chain and not by scene channel,
 * each name after `<prefix>.` when a prefix is set:
 * - `spots.<p>.count`: the number of spots, 0 included,
 *   MeasurementUnit::Dimensionless;
 * - `spots.<p>.peak.sum`: the sum of the plane's own samples, not of the
 *   response, at the spots, MeasurementUnit::Intensity; 0 without a spot;
 * - `spots.<p>.peak.mean`: that sum over the count, MeasurementUnit::Intensity;
 *   nothing without a spot.
 *
 * For each pair p/q of `ratios`, after the same prefix:
 * - `spots.ratio.<p>.<q>`: `spots.<p>.count` over `spots.<q>.count`,
 *   MeasurementUnit::Dimensionless; 0 when only plane q has spots, nothing when
 *   plane q has none.
 *
 * A sum or mean that is not finite is left out. A pixel whose sample is NaN or
 * infinite is no spot; a NaN also keeps every pixel whose kernel reaches it from
 * being one.
 *
 * The figures go to OperationContext::annotationSink(), on the objects of the
 * layer the raster was bound with; a run without that sink asserts nothing. An
 * object may be asserted more than once in a chain with a later halo, as for
 * makeMeasureIntensity().
 *
 * The first tile fails with InvalidArgumentError when nothing is bound under
 * `objects`, when it was bound without a layer, when it is not one `Int64`
 * plane, and when `ratios` names a plane the input does not have; a tile fails so
 * when, grown by `maximumObjectSizePx + 1 + minimumDistancePx` on every side, it
 * has too many pixels.
 * @param parameters The parameters; not moved-from.
 * @return The operation.
 * @throws InvalidArgumentError When a value is outside its range; the message
 * names it.
 * @throws std::bad_alloc When allocation fails.
 * @par Thread-safety
 * Safe to call concurrently; the operation's apply() may run concurrently.
 * @par Requirements
 * UR-SEG-21, UR-SEG-14
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeMeasureSpots(const MeasureSpotsParameters& parameters);

} // namespace slideio::processor
