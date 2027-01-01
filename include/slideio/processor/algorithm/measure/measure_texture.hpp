// Requirements: UR-SEG-19, UR-SEG-14
#pragma once

/**
 * @file measure_texture.hpp
 * @brief `measure.texture`: measures the texture of the chain's planes under
 * the objects of another layer, and asserts the results on those objects.
 *
 * The objects reach the operation as those of `measure.intensity` do, as a
 * bound raster of their anchors (StageDefinition::readsLayerAsRaster() with
 * LayerRasterContent::ObjectAnchor); nothing is written to their layer but the
 * asserted measurements.
 */

#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct MeasureTextureParametersAccess;
} // namespace detail

/**
 * @brief The parameters of `measure.texture` (makeMeasureTexture()).
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, range() under two, so the typed factory and the catalog
 * build the same operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `objects` | string | required | the binding of the measured layer's anchor raster, not empty |
 * | `features` | string | `Haralick,LocalBinaryPatterns,Entropy,LocalStdDev` | one or more of those four, separated by commas, without spaces or repeats |
 * | `levels` | int | 8 | 2 to 64 |
 * | `rangeMin` | double | absent | finite; with `rangeMax` only |
 * | `rangeMax` | double | absent | finite, above `rangeMin`; with `rangeMin` only |
 * | `distancesPx` | string | `1` | one to eight increasing integers from 1 to 64, separated by commas, without spaces |
 * | `windowPx` | int | 5 | odd, 3 to 31 |
 * | `maximumObjectSizePx` | int | 256 | 1 to 4096 |
 * | `prefix` | string | `""`: none | |
 *
 * The distances, the window and the size are in pixels at the run's analysis
 * level. A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-19
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS MeasureTextureParameters {
public:
    /**
     * @brief Creates the default parameters: no object binding (which
     * makeMeasureTexture() refuses), every feature, 8 levels over each
     * object's own range, distance 1, a window of 5 pixels, objects of up to
     * 256 pixels, no prefix.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters(const MeasureTextureParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters(MeasureTextureParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& operator=(const MeasureTextureParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& operator=(MeasureTextureParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    ~MeasureTextureParameters();

    /**
     * @brief Names the bound raster of the measured objects: the `Int64`
     * LayerRasterContent::ObjectAnchor raster of their layer, bound with that
     * layer.
     * @param bindingName The binding's name, UTF-8; not null; copied; checked
     * by makeMeasureTexture(): not empty.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& objects(const char* bindingName);
    /**
     * @brief Selects the families of figures asserted on each object.
     * @param list One or more of `Haralick`, `LocalBinaryPatterns`, `Entropy`
     * and `LocalStdDev`, separated by commas, without spaces or repeats; not
     * null; copied; checked by makeMeasureTexture().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p list is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& features(const char* list);
    /**
     * @brief Sets the number of grey levels the samples are quantised to for
     * `Haralick` and `Entropy`.
     * @param levels The levels; checked by makeMeasureTexture(): 2 to 64.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& levels(int32_t levels);
    /**
     * @brief Fixes the range of samples the grey levels span, the same for
     * every object and plane; a sample outside it falls into the nearer end
     * level. Without a call each object's own smallest and largest finite
     * samples in the plane span them.
     * @param minimum The low end, `rangeMin`; checked by makeMeasureTexture():
     * finite.
     * @param maximum The high end, `rangeMax`; checked by makeMeasureTexture():
     * finite and above @p minimum.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& range(double minimum, double maximum);
    /**
     * @brief Sets the offset distances of `Haralick`, in level pixels.
     * @param list One to eight increasing integers from 1 to 64, separated by
     * commas, without spaces; not null; copied; checked by
     * makeMeasureTexture().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p list is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& distancesPx(const char* list);
    /**
     * @brief Sets the side of the square window of `LocalStdDev`, in level
     * pixels.
     * @param side The side; checked by makeMeasureTexture(): odd, 3 to 31.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& windowPx(int32_t side);
    /**
     * @brief Sets the largest object extent, in level pixels: the operation's
     * halo is one pixel more on every side.
     *
     * Choose it at least the largest object's extent; an object with parts
     * farther apart than it, or whose halo-side pixels lie under a smaller id,
     * is measured over the visible pixels within the halo and not counted
     * truncated (makeMeasureTexture()).
     * @param size The size; checked by makeMeasureTexture(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-19
     */
    MeasureTextureParameters& maximumObjectSizePx(int32_t size);
    /**
     * @brief Sets the text put before every measurement name, followed by a
     * dot, so one layer can be measured over two chains: `dab` gives
     * `dab.texture.0.entropy`. One dot at the end of the text is taken as that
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
     * UR-SEG-19
     */
    MeasureTextureParameters& prefix(const char* text);

private:
    friend struct detail::MeasureTextureParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `measure.texture`: Joint over any number of planes of one
 * type, every input type, halo `maximumObjectSizePx + 1` on every side; the
 * output is the input, byte for byte.
 *
 * The anchor raster bound under `objects`, which tile measures an object, which
 * objects are skipped and counted truncated, and what `maximumObjectSizePx`
 * must cover are as for makeMeasureIntensity(). The figures depend only on the
 * object's own pixels, so they do not change with the tile size.
 *
 * For each input plane p, counted from 0 in the chain and not by scene channel,
 * each name after `<prefix>.` when a prefix is set:
 * - **`Entropy`**: `texture.<p>.entropy`, the Shannon entropy in bits of the
 *   object's grey-level histogram, MeasurementUnit::Dimensionless. A sample v
 *   is in level `floor((v - lo) * levels / (hi - lo))`, at most `levels - 1`,
 *   where lo and hi are the object's smallest and largest finite samples in the
 *   plane, or `rangeMin` and `rangeMax`, to which samples outside are clipped;
 *   when lo equals hi every sample is in level 0.
 * - **`LocalStdDev`**: `texture.<p>.localStdDev`, the mean, over the pixels
 *   whose `windowPx` x `windowPx` window lies wholly in the object, of the
 *   population deviation of the window's samples, MeasurementUnit::Intensity;
 *   nothing when no window fits.
 * - **`Haralick`**: `texture.<p>.haralick.<d>.<statistic>` for each distance d
 *   of `distancesPx`, MeasurementUnit::Dimensionless, from the symmetric
 *   co-occurrence matrix of the grey levels, those of `Entropy`, over the pixel
 *   pairs that lie both in the object: `angularSecondMoment`, `contrast`,
 *   `correlation`, `variance`, `inverseDifferenceMoment`, `sumAverage`,
 *   `sumVariance`, `sumEntropy`, `entropy`, `differenceVariance`,
 *   `differenceEntropy`, `informationMeasure1` and `informationMeasure2`,
 *   entropies in bits. Each is the mean over the offsets (d, 0), (d, d), (0, d)
 *   and (-d, d) that have a pair and where it is defined; nothing when there is
 *   none.
 * - **`LocalBinaryPatterns`**: `texture.<p>.lbp.<bin>`, bin 0 to 9, the share
 *   of each pattern among the pixels whose eight neighbours all lie in the
 *   object, MeasurementUnit::Dimensionless. A neighbour's bit is set when its
 *   sample is not below the pixel's; a pattern with at most two changes around
 *   the circle is in the bin of its number of set bits, every other one in
 *   bin 9. Nothing when no pixel has its eight neighbours.
 *
 * A NaN sample counts as outside the object. A plane without a finite sample
 * yields nothing, and a figure that is not finite is left out.
 *
 * The figures go to OperationContext::annotationSink(), on the objects of the
 * layer the raster was bound with; a run without that sink asserts nothing. An
 * object may be asserted more than once in a chain with a later halo, as for
 * makeMeasureIntensity().
 *
 * The first tile fails with InvalidArgumentError when nothing is bound under
 * `objects`, when it was bound without a layer, and when it is not one `Int64`
 * plane.
 * @param parameters The parameters; not moved-from.
 * @return The operation.
 * @throws InvalidArgumentError When a value is outside its range; the message
 * names it.
 * @throws std::bad_alloc When allocation fails.
 * @par Thread-safety
 * Safe to call concurrently; the operation's apply() may run concurrently.
 * @par Requirements
 * UR-SEG-19, UR-SEG-14
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeMeasureTexture(const MeasureTextureParameters& parameters);

} // namespace slideio::processor
