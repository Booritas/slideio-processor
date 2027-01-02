// Requirements: UR-SEG-20
#pragma once

/**
 * @file texture.hpp
 * @brief `pixel.texture`: planes of texture figures, each pixel's taken over the
 * square window around it.
 *
 * The figures are those `measure.texture` asserts on objects
 * (measure_texture.hpp), here at every pixel of the level.
 */

#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct PixelTextureParametersAccess;
} // namespace detail

/**
 * @brief The parameters of `pixel.texture` (makePixelTexture()).
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, range() under two, so the typed factory and the catalog
 * build the same operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `features` | string | `haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,localStdDev` | the words of features(), separated by commas |
 * | `levels` | int | 8 | 2 to 64 |
 * | `rangeMin` | double | absent | finite; with `rangeMax` only |
 * | `rangeMax` | double | absent | finite, above `rangeMin`; with `rangeMin` only |
 * | `distancesPx` | string | `1` | one to eight increasing integers from 1 to 64, each below `windowPx`, separated by commas, without spaces |
 * | `windowPx` | int | 15 | odd, 3 to 63 |
 *
 * The distances and the window are in pixels at the run's analysis level. A
 * moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-20
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS PixelTextureParameters {
public:
    /**
     * @brief Creates the default parameters: the six default planes, 8 levels
     * over the input type's range, distance 1, a window of 15 pixels.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters(const PixelTextureParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters(PixelTextureParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& operator=(const PixelTextureParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& operator=(PixelTextureParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    ~PixelTextureParameters();

    /**
     * @brief Selects the output planes.
     *
     * Each word selects one or more planes, whose order is fixed and does not
     * follow the list (makePixelTexture()):
     * - `haralick.<statistic>`: the statistic, one plane per distance; one of
     *   `angularSecondMoment`, `contrast`, `correlation`, `variance`,
     *   `inverseDifferenceMoment`, `sumAverage`, `sumVariance`, `sumEntropy`,
     *   `entropy`, `differenceVariance`, `differenceEntropy`,
     *   `informationMeasure1` and `informationMeasure2`;
     * - `haralick`: all thirteen;
     * - `lbp.<bin>`: one bin, 0 to 9, of the local binary patterns;
     * - `lbp`: all ten;
     * - `entropy`: the grey-level entropy;
     * - `localStdDev`: the local standard deviation.
     * @param list The words, separated by commas; spaces around a word are
     * ignored; not null; copied; checked by makePixelTexture(): not empty, and
     * no plane selected twice.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p list is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& features(const char* list);
    /**
     * @brief Sets the number of grey levels the samples are quantised to for
     * the `haralick` and `entropy` planes.
     * @param levels The levels; checked by makePixelTexture(): 2 to 64.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& levels(int32_t levels);
    /**
     * @brief Sets the range of samples the grey levels span, the same for every
     * window; a sample outside it falls into the nearer end level. Without a
     * call an integer input's type range spans them, and a float input is
     * refused.
     * @param minimum The low end, `rangeMin`; checked by makePixelTexture():
     * finite.
     * @param maximum The high end, `rangeMax`; checked by makePixelTexture():
     * finite and above @p minimum.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& range(double minimum, double maximum);
    /**
     * @brief Sets the offset distances of the `haralick` planes, in level
     * pixels.
     * @param list One to eight increasing integers from 1 to 64, separated by
     * commas, without spaces; not null; copied; checked by makePixelTexture(),
     * also to be below the window's side.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p list is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& distancesPx(const char* list);
    /**
     * @brief Sets the side of the square window, in level pixels: the
     * operation's halo is half of it, rounded down, on every side.
     * @param side The side; checked by makePixelTexture(): odd, 3 to 63.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-20
     */
    PixelTextureParameters& windowPx(int32_t side);

private:
    friend struct detail::PixelTextureParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `pixel.texture`: Joint over exactly one plane, every input type
 * but `Int64` and `UInt64`, halo `windowPx / 2` on every side; the output is one
 * plane per selected figure, `Float64` for `Float64` input and else `Float32`.
 *
 * Whatever the order of `features`, the planes come in this one: for each
 * distance ascending, the selected `haralick` statistics in the order features()
 * lists them; the selected `lbp` bins ascending; `entropy`; `localStdDev`.
 *
 * A pixel's window is the `windowPx` x `windowPx` square centred on it, without
 * its part beyond the level. A NaN sample is left out of every window; an
 * infinity is a sample. The planes:
 * - **`entropy`**: the Shannon entropy in bits of the window's grey-level
 *   histogram. A sample v is in level `floor((v - lo) * levels / (hi - lo))`,
 *   from 0 to `levels - 1`, where lo and hi are `rangeMin` and `rangeMax`, or
 *   without them the ends of the input type's range.
 * - **`localStdDev`**: the population standard deviation of the window's samples
 *   as they are, NaN when a sample is infinite or the sums overflow.
 * - **`haralick.<statistic>`**, at a distance d: the statistic of the symmetric
 *   co-occurrence matrix of the grey levels, over the pixel pairs with both ends
 *   in the window, averaged over the offsets (d, 0), (d, d), (0, d) and (-d, d)
 *   where it is defined. NaN where it is defined at none, as `correlation` is in
 *   a flat window, and every statistic in a window without a pair.
 * - **`lbp.<bin>`**: the fraction of the window's centres whose local binary
 *   pattern is in the bin. A centre is a sample whose eight neighbours are all
 *   samples in the window. Its pattern has a bit for each neighbour, set where
 *   the neighbour is not below the centre, comparing the samples as they are. A
 *   pattern with at most two changes between adjacent bits around the circle is
 *   in the bin of its number of set bits, 0 to 8, and every other one in bin 9.
 *   NaN in a window without a centre.
 *
 * Where the window has no sample every plane is NaN.
 *
 * A float input needs `rangeMin` and `rangeMax`, having no type range to
 * quantise over. The type is checked as each tile is evaluated, so without them
 * the run passes validation and fails at its first tile, with
 * UnsupportedDataTypeError naming the type as the cause.
 * @param parameters The parameters; not moved-from.
 * @return The operation.
 * @throws InvalidArgumentError When a value is outside its range; the message
 * names it.
 * @throws std::bad_alloc When allocation fails.
 * @par Thread-safety
 * Safe to call concurrently; the operation's apply() may run concurrently.
 * @par Requirements
 * UR-SEG-20
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makePixelTexture(const PixelTextureParameters& parameters);

} // namespace slideio::processor
