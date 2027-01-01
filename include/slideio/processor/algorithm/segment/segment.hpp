// Requirements: UR-SEG-1, UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-SEG-7, UR-SEG-8, UR-SEG-9, UR-SEG-10, UR-SEG-11, UR-SEG-13, UR-SEG-15
#pragma once

/**
 * @file segment.hpp
 * @brief Segmentation operations: Connectivity, the connected-components
 * labelling with its per-object measurements, the local maxima of a plane as
 * one-pixel objects, the contours of a label raster,
 * the marker-controlled watershed that separates touching objects, tissue
 * detection on brightfield RGB and on fluorescence, and the multiresolution
 * segmentation that grows regions to a scale.
 *
 * A segmentation operation writes objects to a layer of the run. Each object is
 * found on the tile it lies in; one cut by tile seams is emitted in fragments
 * the run merges, so its geometry and measurements are those a single tile
 * covering the level would give. Every object, whole or merged, is then
 * finished by its operation: holes kept or removed, area filters applied and
 * the selected measurements kept, in level-0 pixels and, when the scene is
 * calibrated, in micrometres. Areas are in square level-0 pixels at every
 * analysis level.
 */

#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct ConnectedComponentsParametersAccess;
struct LocalMaximaParametersAccess;
struct ContourParametersAccess;
struct WatershedParametersAccess;
struct TissueDetectParametersAccess;
struct MultiresolutionParametersAccess;
struct RefineObjectsParametersAccess;
struct ExpandCellsParametersAccess;
} // namespace detail

/**
 * @brief Which neighbours of a pixel belong to its region.
 *
 * Stored in an operation's parameters as its enumerator spelling,
 * `"FourConnected"` or `"EightConnected"`.
 * @par Requirements
 * UR-SEG-2
 */
enum class Connectivity : int32_t {
    FourConnected, ///< The pixels sharing a side.
    EightConnected ///< The pixels sharing a side or a corner.
};

/**
 * @brief The parameters of `segment.connected_components`, set one by one and
 * passed to makeConnectedComponents().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `connectivity` | string | `"EightConnected"` | a Connectivity spelling |
 * | `minimumAreaPx` | int | 0 | at least 0 |
 * | `maximumAreaPx` | int | 0 (unbounded) | at least 0; when not 0, at least `minimumAreaPx` |
 * | `extractHoles` | bool | true | |
 * | `measurements` | string | MeasurementSelection::standard(): `"Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape"` | MeasurementKind spellings separated by commas, without spaces; `IntensityIntegrated` is opt-in |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-2, UR-SEG-4, UR-SEG-5, UR-SEG-7
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ConnectedComponentsParameters {
public:
    /**
     * @brief Creates the default parameters: 8-connected, no area bounds,
     * holes kept, every measurement, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters(const ConnectedComponentsParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters(ConnectedComponentsParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters& operator=(const ConnectedComponentsParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters& operator=(ConnectedComponentsParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ~ConnectedComponentsParameters();

    /**
     * @brief Sets which neighbours join a region; `EightConnected` by default.
     * @param connectivity The connectivity; checked by makeConnectedComponents().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters& connectivity(Connectivity connectivity);
    /**
     * @brief Sets the smallest area an object may have to be kept, in square
     * level-0 pixels, inclusive; 0 by default (no lower bound).
     * @param areaPx The bound; checked by makeConnectedComponents().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-7
     */
    ConnectedComponentsParameters& minimumAreaPx(int64_t areaPx);
    /**
     * @brief Sets the largest area an object may have to be kept, in square
     * level-0 pixels, inclusive; 0 by default (no upper bound).
     * @param areaPx The bound, or 0; checked by makeConnectedComponents().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-7
     */
    ConnectedComponentsParameters& maximumAreaPx(int64_t areaPx);
    /**
     * @brief Sets whether an object keeps its holes as separate rings; true by
     * default. Without them, the object's area and perimeter are those of its
     * outer ring, and its intensity statistics stay over its own pixels.
     * @param extract True to keep the holes.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-4
     */
    ConnectedComponentsParameters& extractHoles(bool extract);
    /**
     * @brief Sets which measurements each object keeps;
     * MeasurementSelection::standard(), every kind but PlaneMean and IntensityIntegrated, by default.
     *
     * The intensity kinds are taken over the scene's samples of the channels
     * the operation's input planes 1 to 3 carry, as read, whatever the earlier
     * operations of the chain did to them (see the operation's factory).
     * @param selection The kinds; may be empty, which keeps none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-5
     */
    ConnectedComponentsParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Names the bound layer the objects go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ConnectedComponentsParameters& targetLayer(const char* layerName);

private:
    friend struct detail::ConnectedComponentsParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.connected_components`: Joint over one to four
 * planes, halo none, every input type, one `Int32` output plane, producing
 * objects.
 *
 * Plane 0 is segmented: a pixel is foreground when its sample is neither 0 nor
 * NaN. Each maximal set of foreground pixels connected under the chosen
 * Connectivity is one object, its outline and holes traced along pixel edges
 * in level-0 coordinates (UR-SEG-4); an object cut by tile seams is merged,
 * diagonal contacts across a seam included when 8-connected. Planes 1 to 3
 * are measured, so the run selects at most four channels, the first of them
 * segmented: validating a run that gives the operation more fails with
 * InvalidArgumentError, and so does its outputPlaneCount() asked for more
 * than four. An object's `intensity.<c>.mean`, `.stddev`, `.min` and `.max`
 * for each such plane's source channel c are over the object's own pixels,
 * NaN samples skipped and infinite ones counted. The geometric measurements
 * are `area`, `perimeter`, `centroid.x`, `centroid.y` and `boundingBox.x`,
 * `.y`, `.width`, `.height` in level-0 pixels, each also in micrometres, as
 * `<name>.um` or `area.um2`, when the scene is calibrated, and the
 * dimensionless `compactness` (perimeter / √area) and `smoothness` (perimeter
 * / the bounding box's perimeter), neither set on an object whose area or box
 * is 0; only the kinds selected are kept. An object whose final area lies
 * outside the bounds is discarded before it is stored, however it was
 * assembled (UR-SEG-7).
 *
 * The measured samples are the scene's, as read: for each of input planes 1
 * onward, the selected channel it carries, through
 * OperationContext::sourceInput(), not the plane itself. A chain blurring and
 * thresholding before labelling segments the thresholded plane 0 and measures
 * the unblurred samples of the other channels, so `intensity.<c>.*` always
 * describes channel c as it is in the scene. A channel carried by several
 * input planes is measured once.
 * Derived planes (stain densities, HSV) are therefore never measured in the
 * same chain; to measure them, derive them in an inner pipeline and run this
 * operation over its Pipeline::asScene(), whose samples they then are.
 *
 * The output plane holds, for each pixel of an object, the object's 1-based
 * index among the objects of its tile in the order their first pixel is met
 * row by row, and 0 elsewhere. The index is local to the tile: it is a view
 * for inspection, not an object's identity.
 *
 * By name, an unknown key, a value of the wrong type or a value out of range,
 * an unknown measurement kind among them, throws InvalidArgumentError naming
 * the key, never the value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from, the
 * connectivity is not an enumerator, an area bound is negative, or
 * `maximumAreaPx` is neither 0 nor at least `minimumAreaPx`; the message names
 * the operation and the parameter, never the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-SEG-7
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeConnectedComponents(const ConnectedComponentsParameters& parameters);

/**
 * @brief The parameters of `segment.local_maxima`, set one by one and passed to
 * makeLocalMaxima().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `minimumDistancePx` | int | 5 | 1 to 4096 |
 * | `minimumValue` | double | 0.0 | finite |
 * | `measurements` | string | MeasurementSelection::geometryOnly(): `"Area,Perimeter,Centroid,BoundingBox,Shape"` | MeasurementKind spellings separated by commas, without spaces |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-15
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS LocalMaximaParameters {
public:
    /**
     * @brief Creates the default parameters: distance 5, floor 0, geometry
     * measurements only, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters(const LocalMaximaParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters(LocalMaximaParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters& operator=(const LocalMaximaParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters& operator=(LocalMaximaParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    ~LocalMaximaParameters();

    /**
     * @brief Sets the suppression distance in pixels of the analysis level; 5 by
     * default. Within it (Chebyshev) only the pixel that comes first is a
     * maximum.
     * @param distancePx The distance; checked by makeLocalMaxima().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters& minimumDistancePx(int32_t distancePx);
    /**
     * @brief Sets the value a maximum must be above, in plane 0's units; 0 by
     * default.
     * @param value The floor; checked by makeLocalMaxima().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters& minimumValue(double value);
    /**
     * @brief Sets which measurements each object keeps;
     * MeasurementSelection::geometryOnly() by default.
     *
     * MeasurementKind::PlaneMean records the value of each input plane at the
     * maximum. The intensity kinds are taken over the scene's samples of the
     * channels input planes 1 to 3 carry, as for `segment.connected_components`.
     * @param selection The kinds; may be empty, which keeps none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15, UR-SEG-5
     */
    LocalMaximaParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Names the bound layer the objects go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-15
     */
    LocalMaximaParameters& targetLayer(const char* layerName);

private:
    friend struct detail::LocalMaximaParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.local_maxima`: Joint over one to four planes, halo
 * `minimumDistancePx` on every side, every input type, one `Int32` output
 * plane, producing objects.
 *
 * A pixel of plane 0 is a maximum when its value is above `minimumValue` and it
 * comes before every other pixel within `minimumDistancePx` (Chebyshev):
 * greater, or equal and above it, or equal on the same row and to its left. A
 * plateau thus gives its topmost, then leftmost, pixel, and a pixel that is not
 * a maximum still suppresses its lower neighbours. Zero is an ordinary value; a
 * NaN is never a maximum and suppresses nothing, and neither does anything
 * beyond the level. When the level's rect is unknown, in a context built outside
 * a run, the zeros the halo holds there do count. Values are compared as
 * doubles, exactly for every type but 64-bit integers beyond 2^53 in magnitude.
 *
 * Each maximum is one object, the square of that pixel in level-0 coordinates,
 * whose anchor is the pixel's, so a layer of maxima, read back as a
 * LayerRasterContent::ObjectAnchor raster at the same level, can seed
 * `segment.watershed`. At an integer level scale the raster marks exactly that
 * pixel; at any other it can also mark adjacent pixels, all with the seed's
 * value, and which ones can depend on the tile size. An object is emitted whole
 * by the tile holding its pixel and never merged, so the result does not depend
 * on the tiling. A restriction is not read by the search: a restricted run keeps the
 * unrestricted run's maxima that lie inside it.
 *
 * With MeasurementKind::PlaneMean an object carries the value of each input
 * plane i at its pixel as `plane.<i>.mean`: over `pixel.blob_response`, the
 * response and the scale that gave it. The other kinds are those of
 * `segment.connected_components`, planes 1 to 3 measured on the scene's samples
 * as read; validating a run that gives the operation more than four planes
 * fails with InvalidArgumentError, and so does its outputPlaneCount().
 *
 * The output plane holds a label at each maximum of the tile, 1 upwards row by
 * row, and 0 elsewhere; the label is local to the tile.
 *
 * By name, an unknown key, a value of the wrong type or a value out of range,
 * an unknown measurement kind among them, throws InvalidArgumentError naming
 * the key, never the value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from,
 * `minimumDistancePx` is outside 1 to 4096 or `minimumValue` is not finite; the
 * message names the operation and the parameter, never the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-15, UR-SEG-4, UR-SEG-5, UR-SEG-6
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeLocalMaxima(const LocalMaximaParameters& parameters);

/**
 * @brief How `segment.contours` reads the values of its label raster.
 *
 * Stored in the operation's parameters as its enumerator spelling,
 * `"Distinct"` or `"Foreground"`; only `"Foreground"` is recorded.
 * @par Requirements
 * UR-SEG-13
 */
enum class ValueMode : int32_t {
    /// Each connected set of one equal value is a region; touching regions of
    /// different values are different objects.
    Distinct,
    /// Every pixel neither 0 nor NaN is one foreground; touching regions of
    /// different values are one object.
    Foreground
};

/**
 * @brief The parameters of `segment.contours`, set one by one and passed to
 * makeContourExtraction().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `includeHoles` | bool | true | |
 * | `valueMode` | string | absent: `"Distinct"` | a ValueMode spelling; recorded only when `"Foreground"` |
 * | `valueMeasurement` | string | absent: no such measurement | a measurement name other than `area`, `area.um2`, `perimeter` and `perimeter.um`; used only with `"Distinct"` |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-2, UR-SEG-4, UR-SEG-13
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ContourParameters {
public:
    /**
     * @brief Creates the default parameters: holes kept, regions of distinct
     * values, no value measurement, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters(const ContourParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters(ContourParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters& operator=(const ContourParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters& operator=(ContourParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ~ContourParameters();

    /**
     * @brief Sets whether an object keeps its holes as separate rings; true by
     * default. Without them, the object's area and perimeter are those of its
     * outer ring.
     * @param include True to keep the holes.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-4
     */
    ContourParameters& includeHoles(bool include);
    /**
     * @brief Sets whether touching regions of different values are different
     * objects; ValueMode::Distinct, by default, keeps them apart.
     *
     * The default leaves the key out of the parameter bag, so a bag recorded
     * before the key existed is unchanged.
     * @param mode The mode; makeContourExtraction() refuses a value that is
     * not an enumerator.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-13
     */
    ContourParameters& valueMode(ValueMode mode);
    /**
     * @brief Names a measurement that carries each object's label value.
     *
     * Every object gets the value of its region, exactly, in
     * MeasurementUnit::Dimensionless. Used only with ValueMode::Distinct: a
     * ValueMode::Foreground object may hold several values and gets none. An
     * empty name, the default, writes no such measurement and leaves the key
     * out of the parameter bag.
     * @param name The measurement's name, UTF-8; not null; copied.
     * makeContourExtraction() refuses the names the operation writes itself:
     * `area`, `area.um2`, `perimeter` and `perimeter.um`.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p name is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-13
     */
    ContourParameters& valueMeasurement(const char* name);
    /**
     * @brief Names the bound layer the objects go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    ContourParameters& targetLayer(const char* layerName);

private:
    friend struct detail::ContourParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.contours`: PerChannel, halo none, integer inputs up to
 * 32 bits and `Float32`, one `Int32` output plane per input plane, producing
 * objects.
 *
 * The input is a label raster. Each maximal 4-connected set of pixels of one
 * equal value, neither 0 nor NaN, is one object, its outline and holes traced
 * along pixel edges in level-0 coordinates (UR-SEG-4); `Float32` values are
 * compared exactly, so -0 is background as 0 is. Regions of different values
 * may touch: their objects then share the edges between them. An object cut
 * by tile seams is merged from its fragments, and only fragments of one value
 * are joined, so neighbouring regions stay apart across seams too. Two regions
 * of one value touching only at a corner are two objects. That is
 * ValueMode::Distinct, the default; with ValueMode::Foreground every pixel
 * neither 0 nor NaN is one foreground, so regions of different values that share
 * an edge are one object, in one tile and across seams.
 *
 * Nothing is measured but the geometry: each object has `area` and
 * `perimeter` in level-0 pixels, also as `area.um2` and `perimeter.um` when
 * the scene is calibrated. Without holes kept, they are those of the outer
 * ring. With `valueMeasurement` set and ValueMode::Distinct, each object also
 * carries its region's value under that name.
 *
 * The operation runs on exactly one channel, the label raster: run per
 * channel over several, it would store every region once per channel under
 * one id, so validating a run that gives it more than one plane fails with
 * InvalidArgumentError.
 *
 * The output plane holds, for each pixel of an object, the object's 1-based
 * index among the objects of its tile in the order their first pixel is met
 * row by row, and 0 elsewhere. The index is local to the tile: it is a view
 * for inspection, not an object's identity.
 *
 * By name, an unknown key, a value of the wrong type or an unknown
 * `valueMode` spelling throws InvalidArgumentError naming the key, never the
 * value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from, the value
 * mode is not an enumerator, or the value measurement is a name the operation
 * writes itself; the message names the operation and the parameter.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-13
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeContourExtraction(const ContourParameters& parameters);

/**
 * @brief Where `segment.watershed` takes its markers, the seeds its basins
 * grow from.
 *
 * Stored in the operation's parameters as its enumerator spelling,
 * `"LocalMaxima"` or `"AuxiliaryRaster"`.
 * @par Requirements
 * UR-SEG-8
 */
enum class WatershedMarkers : int32_t {
    /// Detected in plane 0: a foreground pixel greater than every other
    /// foreground pixel within `minimumMarkerDistancePx`, a plateau giving its
    /// topmost, then leftmost, pixel.
    LocalMaxima,
    /// One basin per distinct value other than -1 of an `Int64` raster bound
    /// to the run under `auxiliaryName`, normally
    /// LayerRasterContent::ObjectAnchor of a coarser stage's objects.
    AuxiliaryRaster
};

/**
 * @brief What `segment.watershed` does with a foreground pixel no marker
 * reaches within `maximumMarkerSpacingPx`.
 *
 * Stored in the operation's parameters as its enumerator spelling, `"Fail"` or
 * `"Drop"`; only `"Drop"` is recorded.
 */
enum class WatershedUnreached : int32_t {
    /// The pixel fails the tile, and so the run.
    Fail,
    /// The pixel is dropped from the result.
    Drop
};

/**
 * @brief The parameters of `segment.watershed`, set one by one and passed to
 * makeWatershed().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `markers` | string | `"LocalMaxima"` | a WatershedMarkers spelling |
 * | `auxiliaryName` | string | `""` | with `AuxiliaryRaster`, the name of a bound raster, not empty |
 * | `minimumMarkerDistancePx` | int | 5 | 1 to `maximumMarkerSpacingPx` |
 * | `maximumMarkerSpacingPx` | int | 32 | 1 to 1073741823; 1 to 536870911 with `unreachedForeground` `"Drop"` |
 * | `minimumAreaPx` | int | 0 | at least 0 |
 * | `measurements` | string | MeasurementSelection::standard(): `"Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape"` | MeasurementKind spellings separated by commas, without spaces; `IntensityIntegrated` is opt-in |
 * | `minimumMarkerValue` | double | absent: every local maximum is a marker | finite; only with `LocalMaxima` |
 * | `unreachedForeground` | string | absent (`"Fail"`) | `"Fail"` or `"Drop"`; recorded only when `"Drop"` |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-2, UR-SEG-5, UR-SEG-7, UR-SEG-8
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS WatershedParameters {
public:
    /**
     * @brief Creates the default parameters: markers at local maxima at least
     * 5 pixels apart, a spacing of 32 pixels, no area bound, every
     * measurement, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters(const WatershedParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters(WatershedParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& operator=(const WatershedParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& operator=(WatershedParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    ~WatershedParameters();

    /**
     * @brief Sets where the markers come from; `LocalMaxima` by default.
     * @param markers The source; checked by makeWatershed().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& markers(WatershedMarkers markers);
    /**
     * @brief Names the bound raster the markers are read from with
     * `AuxiliaryRaster`; empty by default, and ignored with `LocalMaxima`.
     * @param bindingName The binding's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& auxiliaryName(const char* bindingName);
    /**
     * @brief Sets how far apart, in level pixels and Chebyshev distance, two
     * local maxima must be to be two markers; 5 by default. Used with
     * `LocalMaxima`.
     * @param distancePx The distance; checked by makeWatershed().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& minimumMarkerDistancePx(int32_t distancePx);
    /**
     * @brief Sets the reach of a basin, in level pixels and Chebyshev
     * distance; 32 by default.
     *
     * The bound that makes the operation tileable, and a hard one: every
     * foreground pixel must lie within this distance of the marker pixel its
     * basin reached it from. It derives the halo, 2 * spacing + 1, or
     * 4 * spacing + 1 when `unreachedForeground` is `Drop`. Exceeding it fails
     * the run unless `unreachedForeground` is `Drop`, which leaves it out and
     * counts it; it is never approximated.
     *
     * Markers must lie within the spacing of every pixel, so the input
     * flooded should peak inside each object: on a plateau, and so on a
     * binary mask, only the topmost-leftmost pixels are markers, and the
     * spacing is usually exceeded. Flood a distance transform of the mask
     * instead.
     * @param spacingPx The distance; checked by makeWatershed(): 1 to
     * 1073741823, or 1 to 536870911 with `Drop`, so the halo fits an `int32_t`.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& maximumMarkerSpacingPx(int32_t spacingPx);
    /**
     * @brief Sets the smallest area an object may have to be kept, in square
     * level-0 pixels, inclusive; 0 by default (no lower bound).
     * @param areaPx The bound; checked by makeWatershed().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-7
     */
    WatershedParameters& minimumAreaPx(int64_t areaPx);
    /**
     * @brief Sets which measurements each object keeps;
     * MeasurementSelection::standard(), every kind but PlaneMean and IntensityIntegrated, by default.
     *
     * The intensity kinds are taken over the scene's samples of the channels
     * the operation's input planes 1 to 3 carry, as read, whatever the earlier
     * operations of the chain did to them (see the operation's factory).
     * @param selection The kinds; may be empty, which keeps none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-5
     */
    WatershedParameters& measurements(const MeasurementSelection& selection);

    /**
     * @brief Sets the least value a local maximum may have to be a marker.
     *
     * With `LocalMaxima` markers, a pixel whose value is below @p value is
     * simply not a marker; it still floods and counts as foreground, so a
     * region left with no marker within
     * `maximumMarkerSpacingPx` fails the reach check. Absent by default, so
     * that the default configuration, and every recorded stage, is unchanged;
     * the key is left out of the parameter bag until this is called. Refused
     * with `AuxiliaryRaster` markers when the operation is made.
     * @param value The floor, finite.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p value is NaN or infinite, or these
     * parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-8
     */
    WatershedParameters& minimumMarkerValue(double value);

    /**
     * @brief Sets what happens to a foreground pixel no marker reaches.
     *
     * `Fail`, the default, fails the run. `Drop` is recorded in the parameter
     * bag under `unreachedForeground` as `"Drop"`; with `Fail` the key is left
     * out, so the default configuration and every recorded stage is unchanged.
     * @param behaviour The behaviour.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     */
    WatershedParameters& unreachedForeground(WatershedUnreached behaviour);

    /**
     * @brief Names the bound layer the objects go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    WatershedParameters& targetLayer(const char* layerName);

private:
    friend struct detail::WatershedParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.watershed`: Joint over one to four planes, halo
 * 2 * `maximumMarkerSpacingPx` + 1 (4 * `maximumMarkerSpacingPx` + 1 when
 * `unreachedForeground` is `Drop`), every input type, one `Int32` output
 * plane, producing objects.
 *
 * Plane 0 is flooded: a pixel is foreground when its sample is neither 0 nor
 * NaN, and only foreground is flooded. Basins grow from the markers downhill,
 * through a frontier: the unflooded foreground pixels beside a flooded one.
 * The frontier pixel of highest value is flooded next, ties by level
 * coordinates (row, then column), and joins the basin of its highest flooded
 * side neighbour at that time (ties again by level coordinates); a pixel joins
 * the frontier only once a neighbour is flooded, so this is not a sort of the
 * whole tile. With `Drop`, claims are bounded: a flooded side neighbour may
 * claim a pixel only if its seed, the marker pixel its flood started from,
 * lies within `maximumMarkerSpacingPx` (Chebyshev) of the pixel, and the pixel
 * joins the highest such neighbour. A pixel with none stays unflooded and
 * propagates nothing, but may be claimed later, when another neighbour floods
 * from a seed near enough. With `Fail` the flood is unbounded.
 * The order never depends on where the tile lies. Samples are compared as
 * doubles, exactly for every type but 64-bit integers beyond 2^53 in
 * magnitude. Each basin's 4-connected
 * parts are its objects, traced along pixel edges in level-0 coordinates
 * (UR-SEG-4); basins touching each other share the edges between them and
 * stay apart across tile seams.
 *
 * Markers with `LocalMaxima` are the foreground pixels greater than every
 * other foreground pixel within `minimumMarkerDistancePx`, a pixel of equal
 * value counting as greater when it lies above, or to the left on the same
 * row; a plateau thus gives its topmost, then leftmost, pixel. With
 * `AuxiliaryRaster`, each foreground pixel whose value in the bound `Int64`
 * raster is not -1 is a marker, one basin per value; the raster covers the
 * same pixels as plane 0.
 * With `minimumMarkerValue` set, a `LocalMaxima` candidate below it is simply
 * not a marker; it still floods and counts as foreground. A region it leaves
 * without a marker within the spacing fails the reach check, or with `Drop`
 * is left out.
 *
 * **The reach is enforced.** A basin's boundary may depend only on markers
 * within `maximumMarkerSpacingPx`, which is what lets each tile decide it from
 * its own halo and keeps the result identical at every tile size (UR-SEG-3).
 * That the halo suffices for every input is checked by tests, not proven: the
 * reach bounds each pixel's distance to its marker, not the flood paths that
 * decide ties between basins (SDS `06-algorithm.md` §6.7).
 * With `Fail`, the default, a foreground pixel no marker reaches, or reached
 * from a marker pixel further than the spacing, fails the tile, and so the
 * run, with InvalidArgumentError;
 * nothing is ever segmented partially in its place. The message names the
 * first such pixel of the tile, in row order, in level coordinates, and the
 * parameters to change, never their values:
 * - reached from too far: "segment.watershed: the foreground at level pixel
 *   (x, y) lies further than maximumMarkerSpacingPx from its marker; …";
 * - not reached: "segment.watershed: no marker within maximumMarkerSpacingPx
 *   reaches the foreground at level pixel (x, y): …", naming as causes a peak
 *   below `minimumMarkerValue` (when set), a higher object within
 *   `minimumMarkerDistancePx`, and an object wider or higher than the spacing.
 *   A tile cannot tell these apart, since a marker may lie beyond its halo.
 *
 * **With `Drop`, unreached foreground is left out.** Nothing fails the reach:
 * every pixel the bounded flood claims lies within the spacing of its seed,
 * and a foreground pixel of the tile it never claims is left out of every
 * object. It takes no basin, is 0 in the output plane and contributes to no
 * measurement. The operation counts those pixels with
 * OperationContext::countDroppedPixels(), once per tile pixel and only where
 * the run's restriction (OperationContext::mask()) admits the pixel, in pixels
 * of the analysis level, so the count does not depend on the tile size; the
 * run reports it as Pipeline::droppedPixelCount(),
 * StageRunner::droppedPixels() and SlideRunResult::stageDroppedPixels().
 * Leaving pixels out can split a basin within a tile; each 4-connected piece
 * is an object. The halo is 4 * `maximumMarkerSpacingPx` + 1, which a harness
 * comparing tiled runs with a whole-image model found tile-invariant
 * (evidence, not proof). For that halo to fit an `int32_t`, the spacing is
 * limited to 536870911, and the working set per tile grows with the halo'd
 * area. Drop is not a cleanup step: a marker inside a large area still floods
 * the part within reach, so keep large areas out with
 * `pixel.remove_large_objects`.
 *
 * **Settings that never fail the reach on a distance transform.** Flooding
 * `pixel.distance_transform` of a mask, the reach holds for every object when:
 * - the mask is opened first (`pixel.morph_open`) with an `Ellipse` element of
 *   width and height 2k + 1, with k at least `minimumMarkerValue` (when set)
 *   and at least `minimumMarkerDistancePx` + 1. Every object the opening keeps
 *   holds a whole disc of radius k, so its peak exceeds k and the floor keeps
 *   it; and two separate objects whose peaks both exceed k lie too far apart
 *   for one's pixels to outrank the other's peak within
 *   `minimumMarkerDistancePx`. Specks, thin lines and spurs, which have no
 *   such disc, are removed;
 * - `maximumMarkerSpacingPx` is at least the largest width or height of an
 *   object: a flat ridge, as in an elongated object of even width, gives one
 *   marker, which then has to reach the whole object;
 * - or `pixel.remove_large_objects` follows the opening, with
 *   `maximumObjectSizePx` at most `maximumMarkerSpacingPx`: only objects
 *   within the spacing are left, so the reach holds even when the cut-off
 *   lets large stained areas through. Those areas are removed, not
 *   segmented. Removal takes the whole 8-connected object, so a nucleus
 *   touching a large stained area, even diagonally, is removed with it; a
 *   cut-off that merges nuclei into large regions loses them silently, so check
 *   the threshold (for example compare object counts with and without the
 *   step).
 *
 * Flood a surface that peaks inside each object, such as a distance transform
 * of a mask or a smoothed intensity. A plateau gives only its topmost-leftmost
 * pixels as markers, so a flat or binary input, a thresholded mask flooded as
 * it is, gives few markers far apart and usually fails the reach rather than
 * separating anything.
 *
 * Planes 1 to 3 are measured, so the run selects at most four channels, the
 * first of them flooded: validating a run that gives the operation more fails
 * with InvalidArgumentError, and so does its outputPlaneCount() asked for more
 * than four. The measurements are those of makeConnectedComponents(): `area`,
 * `perimeter`, `centroid.x`, `centroid.y`, `boundingBox.x`, `.y`, `.width`,
 * `.height` in level-0 pixels, each also in micrometres when the scene is
 * calibrated, the dimensionless `compactness` and `smoothness`, neither set on
 * an object whose area or box is 0, and `intensity.<c>.mean`, `.stddev`, `.min`
 * and `.max` per measured channel c over the object's own pixels, NaN samples
 * skipped and infinite ones counted; only the kinds selected are kept. An
 * object whose final area is below `minimumAreaPx` is discarded before it is
 * stored, however it was assembled (UR-SEG-7). Holes are kept.
 *
 * The measured samples are the scene's, as read: for each of input planes 1
 * onward, the selected channel it carries, through
 * OperationContext::sourceInput(), not the plane itself. A chain smoothing
 * before flooding floods the smoothed plane 0 and measures the unsmoothed
 * samples of the other channels, so `intensity.<c>.*` always describes
 * channel c as it is in the scene. A channel carried by several input planes
 * is measured once.
 * Derived planes (stain densities, HSV) are therefore never measured in the
 * same chain; to measure them, derive them in an inner pipeline and run this
 * operation over its Pipeline::asScene(), whose samples they then are.
 *
 * The output plane holds, for each pixel of an object, the object's 1-based
 * index among the objects of its tile in the order their first pixel is met
 * row by row, and 0 elsewhere. The index is local to the tile: it is a view
 * for inspection, not an object's identity.
 *
 * The working memory is declared per pixel of the halo'd tile, which is large
 * beside the tile when the spacing is: a spacing of 32 grows a 256-pixel tile
 * to 386 pixels a side, or to 514 with `Drop`.
 *
 * By name, an unknown key, a value of the wrong type or a value out of range,
 * an unknown measurement kind among them, throws InvalidArgumentError naming
 * the key, never the value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from, the markers
 * or `unreachedForeground` are not an enumerator, `auxiliaryName` is empty
 * with `AuxiliaryRaster`, a distance is out of its range (the minimum marker
 * distance above the spacing, and a spacing above 536870911 with `Drop`,
 * included), `minimumAreaPx` is negative or `minimumMarkerValue` is set with
 * `AuxiliaryRaster` markers; the message names the operation
 * and the parameter, never the value. A tile throws it when no raster is bound
 * under `auxiliaryName` or the bound one is not one `Int64` plane, naming the
 * parameter and never the binding, and, with `Fail`, when the reach is
 * exceeded.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-SEG-8
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeWatershed(const WatershedParameters& parameters);

/**
 * @brief What `segment.refine_objects` does with a raw object wider or higher
 * than `maximumObjectSizePx`, and with a group of objects an action merges whose
 * mask, the members and the bridges between them, is.
 *
 * Stored in the operation's parameters as its enumerator spelling, `"Keep"`,
 * `"Drop"` or `"Fail"`.
 * @par Requirements
 * UR-SEG-11, UR-SEG-18
 */
enum class OversizeObjects : int32_t {
    /// The object is emitted unchanged, whatever action selects it; of a group,
    /// each member is, unmerged.
    Keep,
    /// The object, or every member of the group, is left out.
    Drop,
    /// The tile, and so the run, fails with InvalidArgumentError naming the
    /// operation, the anchor of the object or of the group's first member, and
    /// the size of its bounding box.
    Fail
};

/**
 * @brief One action of `segment.refine_objects`: the selection it applies to and
 * the chain that segments a selected object, or a group of them the action
 * merges, set one by one and passed to
 * RefineObjectsParameters::addAction().
 *
 * The action is spelt in the operation's `actions` parameter as one element of
 * a JSON array:
 * | Key | Type | Default | Meaning |
 * |---|---|---|---|
 * | `select` | string | required | the binding of the selection raster, not empty |
 * | `operations` | array | `[]` | the chain, in a PipelineSpec's spelling; empty removes the object, or with `mergeDistancePx` 0 or more emits each group whole |
 * | `minimumPieceAreaPx` | int | 0 | at least 0, level pixels |
 * | `maximumNeckRatio` | double | 1 | 0 to 1 |
 * | `mergeDistancePx` | int | absent | -1, which spells absent, to `maximumObjectSizePx`, level pixels |
 * | `minimumBridgeIntensityFraction` | double | 0 | 0 to 1; above 0 only with `mergeDistancePx` 1 or more |
 *
 * The `actions` parameter the operation records holds `mergeDistancePx` only
 * when it is 0 or more, and `minimumBridgeIntensityFraction` only when it is
 * above 0.
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-11, UR-SEG-18
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS RefineAction {
public:
    /**
     * @brief Creates an action with no selection, an empty chain, no minimum
     * piece area, a neck ratio of 1 and no merging.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction();
    /**
     * @brief Copies an action; the copy shares nothing with the original.
     * @param other The action to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction(const RefineAction& other);
    /**
     * @brief Moves an action. The moved-from object may only be assigned to or
     * destroyed.
     * @param other The action to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction(RefineAction&& other) noexcept;
    /**
     * @brief Replaces this action with a copy of another.
     * @param other The action to copy; not moved-from.
     * @return This action.
     * @throws std::bad_alloc When allocation fails; this action is then unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& operator=(const RefineAction& other);
    /**
     * @brief Replaces this action by moving another. The moved-from object may
     * only be assigned to or destroyed.
     * @param other The action to move from.
     * @return This action.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& operator=(RefineAction&& other) noexcept;
    /**
     * @brief Destroys the action.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    ~RefineAction();

    /**
     * @brief Names the selection raster the action applies to: an `Int64`
     * LayerRasterContent::ObjectAnchor raster of the raw layer bound to the run.
     * @param binding The binding's name, UTF-8; not null; copied; checked by
     * makeRefineObjects(): not empty.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When @p binding is null or this action is
     * moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& select(const char* binding);
    /**
     * @brief Appends a step to the action's chain: the catalog operation
     * @p name with @p parameters, created by makeRefineObjects().
     * @param name The operation's catalog name, UTF-8; not null; copied.
     * @param parameters Its parameters; copied.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When @p name is null or this action is
     * moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& addOperation(const char* name, const OperationParameters& parameters);
    /**
     * @brief Sets the area, in level pixels, below which a piece is absorbed
     * into a neighbouring piece; 0 by default.
     * @param areaPx The area; checked by makeRefineObjects(): at least 0.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When this action is moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& minimumPieceAreaPx(int64_t areaPx);
    /**
     * @brief Sets the largest ratio of the cut's width to the narrowest piece's
     * width at which a split is accepted; 1 by default, accepting every split.
     * @param ratio The ratio; checked by makeRefineObjects(): 0 to 1.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When this action is moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineAction& maximumNeckRatio(double ratio);
    /**
     * @brief Makes the action merge the objects its selection names that touch
     * or lie at most @p distancePx apart; -1, the default, merges nothing.
     *
     * The chain then applies to each group of merged objects, the gaps between
     * them filled, as to one object (makeRefineObjects()). With an empty chain
     * a merging action emits each group whole, a selected object that merges
     * with no other unchanged, where an action that merges nothing removes the
     * objects it selects.
     * @param distancePx The largest gap, level pixels; 0 merges touching
     * objects only. Checked by makeRefineObjects(): -1 to
     * `maximumObjectSizePx`.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When this action is moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    RefineAction& mergeDistancePx(int32_t distancePx);
    /**
     * @brief Sets the continuity criterion of a merge across a gap, the least
     * intensity of the bridge as a fraction; 0, the default, switches it off.
     * @param fraction The fraction; checked by makeRefineObjects(): 0 to 1,
     * and above 0 only with a mergeDistancePx() of 1 or more.
     * @return This action, so calls can be chained.
     * @throws InvalidArgumentError When this action is moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    RefineAction& minimumBridgeIntensityFraction(double fraction);

private:
    friend struct detail::RefineObjectsParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief The parameters of `segment.refine_objects`, set one by one and passed
 * to makeRefineObjects().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `auxiliaryName` | string | `""` | the binding of the raw layer's anchor raster, not empty |
 * | `maximumObjectSizePx` | int | 64 | 1 to 4096 |
 * | `oversizeObjects` | string | `"Keep"` | an OversizeObjects spelling |
 * | `actions` | string | `"[]"` | a JSON array of actions (RefineAction) |
 * | `derivedFromEdges` | bool | true | |
 * | `measurements` | string | MeasurementSelection::standard() | MeasurementKind spellings separated by commas, without spaces; `IntensityIntegrated` is opt-in |
 * | `minimumAreaPx` | int | 0 | at least 0 |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-11, UR-SEG-18
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS RefineObjectsParameters {
public:
    /**
     * @brief Creates the default parameters: no raw binding (which
     * makeRefineObjects() refuses), a size of 64, oversize objects kept, no
     * action, derived-from edges, the standard measurements, no area bound, the
     * run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters(const RefineObjectsParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters(RefineObjectsParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& operator=(const RefineObjectsParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& operator=(RefineObjectsParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    ~RefineObjectsParameters();

    /**
     * @brief Names the bound raster of the raw objects: the unfiltered `Int64`
     * LayerRasterContent::ObjectAnchor raster of the layer being refined.
     * @param bindingName The binding's name, UTF-8; not null; copied; checked
     * by makeRefineObjects(): not empty.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& auxiliaryName(const char* bindingName);
    /**
     * @brief Sets the declared size, in level pixels: an object, or a group of
     * merged objects with the bridges between them, whose bounding box is wider
     * or higher is oversize; 64 by default.
     * @param sizePx The size; checked by makeRefineObjects(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    RefineObjectsParameters& maximumObjectSizePx(int32_t sizePx);
    /**
     * @brief Sets what happens to an oversize object or group of merged
     * objects; `Keep` by default.
     * @param behaviour The behaviour; checked by makeRefineObjects().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    RefineObjectsParameters& oversizeObjects(OversizeObjects behaviour);
    /**
     * @brief Appends an action; actions apply in the order they are added, the
     * first whose selection holds an object being the one applied to it.
     * @param action The action; copied; not moved-from.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p action or these parameters are
     * moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& addAction(const RefineAction& action);
    /**
     * @brief Sets whether each emitted object is tagged with the anchors of the
     * raw objects it comes from, one unless an action merged several, so the run
     * asserts a derived-from edge to each; true by default.
     * @param tagged False to emit untagged objects, for a raw layer that is
     * semantic.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    RefineObjectsParameters& derivedFromEdges(bool tagged);
    /**
     * @brief Selects the measurements kept on each object; the standard
     * selection by default.
     * @param selection The kinds; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Sets the smallest area, in square level-0 pixels, of an object
     * that is kept; 0, no bound, by default.
     * @param areaPx The bound; checked by makeRefineObjects(): at least 0.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& minimumAreaPx(int64_t areaPx);
    /**
     * @brief Names the bound layer the objects go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    RefineObjectsParameters& targetLayer(const char* layerName);

private:
    friend struct detail::RefineObjectsParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.refine_objects`: Joint over one to three planes of one
 * type, every input type, halo `maximumObjectSizePx` plus the largest action
 * chain's halo on every side (and 2 D + 4 more when an action merges, D the
 * largest `mergeDistancePx`), one `Int32` output plane, producing objects.
 *
 * The raw objects are read from the `Int64` anchor raster bound under
 * `auxiliaryName`: a raw object in a tile's context is the set of pixels
 * inside the level holding one anchor value other than -1 (a restriction never
 * cuts it; it governs emission only). Each tile does the following:
 * - **Select.** The first action whose selection raster holds an object's
 *   anchor at any of the object's pixels owns the object; with none, the
 *   object is emitted unchanged unless it is oversize.
 * - **Group.** An action with a `mergeDistancePx` of 0 or more merges the
 *   objects it owns into groups, the connected components of a relation. Two
 *   objects are related when
 *   - their gap is at most `mergeDistancePx`: the fewest background pixels a
 *     4-connected path between them crosses, 0 for objects sharing a pixel
 *     side and 1 for two meeting at a corner;
 *   - the path between their nearest pixels is unobstructed: every pixel of it
 *     is background whose nearest raw object, ties to the smaller anchor, is
 *     one of the two;
 *   - with a `minimumBridgeIntensityFraction` above 0 and a gap to cross, the
 *     path is continuous: the minimum of input plane 0 over it is at least that
 *     fraction of the smaller of the two objects' mean samples within 2 pixels
 *     (Chebyshev) of the path.
 *
 *   The bridge of a related pair with a gap is the path and the background
 *   pixels around it nearest to either object whose distances to the two add up
 *   to at most one pixel more than the objects' nearest pixels are apart, as far
 *   as they are 4-connected to the path or to the pair. A group's mask is its
 *   members' pixels and its bridges. Any other object is a group of one, its
 *   mask its own pixels. A group goes on in every tile holding a pixel of its
 *   mask.
 * - **Extent.** An object or a group is oversize when a pixel of its mask lies
 *   on a side of the context that is inside the level, the mask's bounding box
 *   is wider or higher than `maximumObjectSizePx`, or grouping it needed pixels
 *   of the level beyond the context. `oversizeObjects` then keeps it, each
 *   member unchanged as an object of its own, leaves it out, or fails the run
 *   with "segment.refine_objects: the object anchored at level-0 pixel (x, y) is
 *   wider or higher than maximumObjectSizePx (S): its bounding box spans at
 *   least W x H level pixels", or for a group of two or more
 *   "segment.refine_objects: the group of N objects whose first is anchored at
 *   level-0 pixel (x, y) is wider or higher than maximumObjectSizePx (S): its
 *   bounding box spans at least W x H level pixels", the first member being the
 *   one with the smallest anchor.
 * - **Block.** The bounding box of the object or the group's mask, grown by the
 *   action chain's halo, holding the input planes under the mask's pixels and
 *   zero elsewhere, is evaluated by the chain (BlockChain) as its own level.
 * - **Pieces.** An empty chain removes the object, except in a merging action,
 *   which emits the object or the group's mask as one object. Otherwise the
 *   pieces are the 4-connected parts of the mask's pixels the chain's segmenter
 *   labelled, two parts of one label being two pieces and two labels meeting
 *   being two pieces; pixels it left at 0 belong to no piece. No piece removes
 *   the object or the whole group.
 * - **Emit.** Each piece, or the object or the group's mask left whole, is
 *   traced over the tile's pixels, mapped to level 0 and measured over its own
 *   pixels in input planes 0 to 2 (the scene channels behind them, through
 *   OperationContext::sourceInput()); one touching the tile's edge goes to
 *   the seam merger. The join key of a piece, or of an object or a mask left
 *   whole that is not oversize, is the packed level-0 corner of its first pixel
 *   in row-major order at the run's level, a bridge's pixels included; that of
 *   an oversize object, or of each member of an oversize group, is its raw
 *   anchor with bit 62 set. With `derivedFromEdges`, each is tagged with the
 *   anchors of its source objects, ascending and without duplicates
 *   (OperationContext::emitObject()): an object's own anchor; for a merged
 *   object every member's; for a piece of a group those of the members it
 *   shares a pixel with, or every member's when it lies in a bridge alone.
 *   provenanceBinding() names `auxiliaryName`, so the run asserts one
 *   derived-from edge per stored object and source.
 *
 * The run counts what the refinement did: the selected objects removed
 * (OperationContext::countRemovedObjects()), those left whole because their
 * pieces absorbed into one or their split failed the neck test
 * (countKeptWholeObjects()), the raw objects found oversize, kept or left
 * out (countOversizeObjects()), and the raw objects that disappeared into
 * merged ones, one less than its members for each group of two or more that is
 * not oversize (countMergedObjects()). An object, or a group of merged
 * objects, is counted once, by the tile holding its first pixel, a group's
 * bridges included (an oversize one, member by member, by the tile holding the
 * level pixel of the raw anchor) and only where the run's restriction
 * (OperationContext::mask()) admits that pixel, so the counts do not depend
 * on the tile size. One known limit: when the raw layer was segmented at a
 * finer level than the run's, a raw object's anchor pixel need not be one of
 * its run-level pixels, and the oversize count of such a member can then be
 * missed at a tile size whose seam separates the anchor pixel from the object;
 * the other three counts are unaffected. The run reports them as
 * Pipeline::removedObjectCount(),
 * keptWholeObjectCount(), oversizeObjectCount() and mergedObjectCount(),
 * StageRunner::removedObjects(), keptWholeObjects(), oversizeObjects() and
 * mergedObjects(), and SlideRunResult::stageRemovedObjects(),
 * stageKeptWholeObjects(), stageOversizeObjects() and stageMergedObjects().
 *
 * Objects whose final area is below `minimumAreaPx` are discarded before they
 * are stored; holes are kept. The measurements are those of
 * makeConnectedComponents(), and `plane.<i>.mean` over the input planes when
 * PlaneMean is selected.
 *
 * The output plane holds, for each pixel of an emitted object, the object's
 * 1-based index among the objects of its tile in the order their first pixel
 * is met row by row, and 0 elsewhere.
 *
 * Every tile checks, before it emits anything, that `auxiliaryName` and every
 * action's selection are bound to one `Int64` plane, that a selection's layer
 * is `auxiliaryName`'s when both were bound with a layer, and that each
 * action's chain accepts the operation's input type and plane count
 * (BlockChain::validate()); a refusal is InvalidArgumentError naming the
 * operation, the action's index and the binding. These checks need the run's
 * bindings and input, which Operation sees only in apply(): they fire on the
 * first tile of a run, failing the run there, not at Pipeline::validate().
 * Pipeline::validate() itself refuses, with `derivedFromEdges`, an
 * `auxiliaryName` not bound with a layer (provenanceBinding()).
 *
 * By name, an unknown key, a value of the wrong type or out of range, or
 * malformed `actions` throws InvalidArgumentError naming the key and, for an
 * action, its index.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from,
 * `auxiliaryName` or an action's selection is empty, `maximumObjectSizePx` is
 * outside 1 to 4096, `oversizeObjects` is not an enumerator, `minimumAreaPx`
 * or a minimum piece area is negative, a neck ratio is outside 0 to 1, a merge
 * distance is outside -1 to `maximumObjectSizePx`, a bridge intensity fraction
 * is outside 0 to 1 or above 0 without a merge distance of 1 or more, an
 * action's chain names an operation the catalog refuses, has a halo that is
 * not the same on every side, or is refused by BlockChain::validate() for
 * every input type and one to three planes, or the halo does not fit int32;
 * prefixed "segment.refine_objects: ".
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-11, UR-SEG-18, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeRefineObjects(const RefineObjectsParameters& parameters);

/**
 * @brief How `segment.expand_cells` decides which nucleus a pixel goes to.
 *
 * Stored in the operation's parameters as its enumerator spelling; only
 * `"Propagation"` is recorded.
 * @par Requirements
 * UR-SEG-12, UR-SEG-16
 */
enum class CellGrowth : int32_t {
    /// The nucleus nearest in a straight line, whatever the image shows.
    Distance,
    /// The nucleus with the cheapest path over plane 0, the cytoplasm image,
    /// through pixels growth may enter. A step to one of the 8 neighbours costs
    /// sqrt(d^2 + (w * dI)^2), with d its length (1 or sqrt(2)), dI the change
    /// of intensity along it and w `intensityWeight`; a path costs the sum of
    /// its steps, and at most `radiusPx`. A step out of a nucleus's pixel costs
    /// d: the nucleus's own intensity is not compared. In dI a sample above
    /// `intensityCeiling`, when one is set, counts as the ceiling. A pixel outside
    /// every nucleus whose sample is NaN or infinite is neither claimed nor stepped
    /// through. Of equally cheap nuclei the one with the smaller packed level-0
    /// anchor wins.
    Propagation
};

/**
 * @brief The parameters of `segment.expand_cells`, set one by one and passed to
 * makeExpandCells().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `nuclei` | string | required | the binding of the nucleus layer's anchor raster, not empty |
 * | `radiusPx` | int | required | 1 to 4096 |
 * | `maximumNucleusSizePx` | int | required | 1 to 4096 |
 * | `limit` | string | `""`: none | the binding of a raster growth may not enter, not `nuclei` |
 * | `growth` | string | `"Distance"` | a CellGrowth spelling; recorded only as `"Propagation"` |
 * | `intensityWeight` | double | absent: 0 with Propagation | finite, 0 or more; recorded only when set; refused with Distance |
 * | `intensityCeiling` | double | absent: no ceiling | finite; recorded only when set; refused with Distance |
 * | `membraneWidthPx` | int | absent: no membrane compartment | 1 to 32; recorded only when set |
 * | `membranePlane` | int | absent: 0 | 0 to 2, a plane of the input; recorded only when set; refused without `membraneWidthPx` |
 * | `membraneThreshold` | double | absent: no completeness | finite; recorded only when set; refused without `membraneWidthPx` |
 * | `containsEdges` | bool | true | |
 * | `measurements` | string | MeasurementSelection::standard() | MeasurementKind spellings separated by commas, without spaces; `IntensityIntegrated` is opt-in |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * Both sizes and the membrane width are in pixels at the run's analysis level.
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-12, UR-SEG-16, UR-SEG-17
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ExpandCellsParameters {
public:
    /**
     * @brief Creates the default parameters: no nucleus binding, radius or size
     * (which makeExpandCells() refuses), no limit, Distance growth without an
     * intensity weight or ceiling, no membrane, parent edges, the standard
     * measurements, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters(const ExpandCellsParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters(ExpandCellsParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& operator=(const ExpandCellsParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& operator=(ExpandCellsParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ~ExpandCellsParameters();

    /**
     * @brief Names the bound raster of the nuclei: the `Int64`
     * LayerRasterContent::ObjectAnchor raster of the nucleus layer.
     * @param bindingName The binding's name, UTF-8; not null; copied; checked
     * by makeExpandCells(): not empty.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& nuclei(const char* bindingName);
    /**
     * @brief Sets how far a cell grows from its nucleus, in level pixels: the
     * largest Euclidean distance between pixel centres from a pixel of the
     * cell to the nucleus.
     * @param radius The radius; checked by makeExpandCells(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& radiusPx(int32_t radius);
    /**
     * @brief Sets the declared nucleus size, in level pixels: a nucleus whose
     * bounding box is wider or higher is oversize and grows no cell.
     * @param size The size; checked by makeExpandCells(): 1 to 4096.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& maximumNucleusSizePx(int32_t size);
    /**
     * @brief Names the bound raster growth may not enter: a pixel whose first
     * plane is 0 or NaN is claimed by no cell but its own nucleus's.
     * @param bindingName The binding's name, UTF-8; not null; copied; empty,
     * the default, for no limit; checked by makeExpandCells(): not `nuclei`.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& limit(const char* bindingName);
    /**
     * @brief Sets how a pixel's nucleus is chosen; CellGrowth::Distance by
     * default.
     * @param growth The mode; checked by makeExpandCells(): an enumerator.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    ExpandCellsParameters& growth(CellGrowth growth);
    /**
     * @brief Returns how a pixel's nucleus is chosen.
     * @return The mode last set, or CellGrowth::Distance.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    CellGrowth growth() const;
    /**
     * @brief Sets what a change of intensity costs a path against its length,
     * with CellGrowth::Propagation; unset by default, which counts as 0.
     *
     * The weight w is in pixels per unit of plane 0: an intensity change of
     * 1 / w costs as much as one pixel step. It decides the border between
     * neighbouring cells, which follows a dim line between them rather than
     * the bisector when crossing the line costs more than the distance it
     * saves: w of about `radiusPx` / (2 * contrast), with contrast the
     * difference between the cytoplasm and the dim gap in the plane's units.
     * Where a nucleus touches the gap, the step into it costs only its length
     * and crossing only about w * contrast; use up to twice the weight,
     * `radiusPx` / contrast, there.
     * It does not stop a cell at the cytoplasm's edge; that is `limit`'s job.
     * With a very large weight a cell barely leaves its nucleus where the
     * plane varies. Weight 0 leaves the path's length over 8 neighbours, which
     * grows octagons and goes around a limit, so it is not
     * CellGrowth::Distance.
     * @param weight The weight; finite and not negative. makeExpandCells()
     * refuses one set, 0 included, with CellGrowth::Distance.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p weight is negative or not finite
     * (these parameters are then unchanged), or these parameters are
     * moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    ExpandCellsParameters& intensityWeight(double weight);
    /**
     * @brief Tells whether an intensity weight is set.
     * @return True iff intensityWeight(double) set one.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    bool hasIntensityWeight() const;
    /**
     * @brief Returns the intensity weight.
     * @return The weight; 0 if !hasIntensityWeight().
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    double intensityWeight() const;
    /**
     * @brief Sets the intensity above which a path sees no change, with
     * CellGrowth::Propagation; unset by default, which is no ceiling.
     *
     * For a step's cost only, a sample of plane 0 above the ceiling counts as
     * the ceiling. On a plane where more stain is a higher value, a ceiling at
     * the cytoplasm's typical value makes stain denser than the cytoplasm,
     * such as the soft edge of a nucleus outside its detected outline, cost
     * nothing beyond a step's length, while a gap paler than the cytoplasm
     * costs what it did. A ceiling lowered below the cytoplasm takes contrast
     * from the gaps too; one at or below every sample leaves the path's length
     * alone, as weight 0 does.
     *
     * A NaN or infinite sample outside every nucleus blocks its pixel whatever
     * the ceiling, and the measurements are taken from the plane as it is.
     * @param ceiling The ceiling, in the units of plane 0; finite.
     * makeExpandCells() refuses one set with CellGrowth::Distance.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p ceiling is not finite (these
     * parameters are then unchanged), or these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    ExpandCellsParameters& intensityCeiling(double ceiling);
    /**
     * @brief Tells whether an intensity ceiling is set.
     * @return True iff intensityCeiling(double) set one.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    bool hasIntensityCeiling() const;
    /**
     * @brief Returns the intensity ceiling.
     * @return The ceiling; plus infinity if !hasIntensityCeiling().
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-16
     */
    double intensityCeiling() const;
    /**
     * @brief Sets the width of the membrane, a band of the cell's pixels inside
     * its outer boundary; unset by default, which is no membrane compartment.
     *
     * With a width W the cell is its nucleus, its membrane and its cytoplasm,
     * which share no pixel. A pixel of the cell outside its nucleus is membrane
     * when a pixel that is not the cell's, or lies beyond the level, is within
     * W + 1/2 of it, between pixel centres; the cytoplasm is what is left
     * between the nucleus and the band. Without a width the cytoplasm is
     * everything outside the nucleus. Set W at the membrane's thickness: a
     * wider band takes in cytoplasm and dilutes the stain.
     * @param width The width in level pixels; 1 to 32.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p width is outside 1 to 32 (these
     * parameters are then unchanged), or these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    ExpandCellsParameters& membraneWidthPx(int32_t width);
    /**
     * @brief Tells whether a membrane width is set.
     * @return True iff membraneWidthPx(int32_t) set one.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    bool hasMembraneWidthPx() const;
    /**
     * @brief Returns the membrane width.
     * @return The width in level pixels; 0 if !hasMembraneWidthPx().
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    int32_t membraneWidthPx() const;
    /**
     * @brief Sets the input plane the membrane's completeness is judged on;
     * plane 0 by default.
     * @param plane The plane's index in the operation's input; 0 to 2.
     * makeExpandCells() refuses one set, 0 included, without a membrane width;
     * an input without that plane is refused when its plane count is known, by
     * Operation::outputPlaneCount().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p plane is outside 0 to 2 (these
     * parameters are then unchanged), or these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    ExpandCellsParameters& membranePlane(int32_t plane);
    /**
     * @brief Returns the input plane the membrane's completeness is judged on.
     * @return The plane last set, or 0.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    int32_t membranePlane() const;
    /**
     * @brief Sets the intensity from which the membrane counts as stained;
     * unset by default, which measures no completeness.
     *
     * The band is split into 36 sectors of 10 degrees around the nucleus's
     * centroid. A sector is stained when the mean of plane membranePlane()
     * over its band pixels is at or above the threshold, and the completeness
     * is the stained share of the sectors that hold a sample other than NaN.
     * Set it between the membrane means of cells judged negative and of cells
     * judged positive: a ring whose sector means lie at the threshold scores
     * about one half.
     * @param threshold The threshold, in the units of that plane; finite.
     * makeExpandCells() refuses one set without a membrane width.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p threshold is not finite (these
     * parameters are then unchanged), or these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    ExpandCellsParameters& membraneThreshold(double threshold);
    /**
     * @brief Tells whether a membrane threshold is set.
     * @return True iff membraneThreshold(double) set one.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    bool hasMembraneThreshold() const;
    /**
     * @brief Returns the membrane threshold.
     * @return The threshold; NaN if !hasMembraneThreshold().
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12, UR-SEG-17
     */
    double membraneThreshold() const;
    /**
     * @brief Sets whether the run asserts a parent edge from each nucleus to
     * its cell (EmitEdge::Contains); true by default. False emits with
     * EmitEdge::NoEdge, for a cell layer that is not a proper ancestor of the
     * nucleus layer.
     * @param enabled Whether to assert the edges.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& containsEdges(bool enabled);
    /**
     * @brief Selects the measurements kept on each cell; the standard
     * selection by default.
     * @param selection The kinds; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Names the bound layer the cells go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer.
     * @param name The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p name is null or these parameters
     * are moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-12
     */
    ExpandCellsParameters& targetLayer(const char* name);

private:
    friend struct detail::ExpandCellsParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.expand_cells`: Joint over one to three planes of one
 * type, every input type, halo `2 * maximumNucleusSizePx + 2 * radiusPx` on
 * every side, one `Int32` output plane, producing objects: one cell per nucleus.
 *
 * The nuclei are read from the `Int64` anchor raster bound under `nuclei`: each
 * pixel holds the packed level-0 anchor of the nucleus covering it, or -1;
 * pixels beyond the level hold no nucleus. Per tile, over its halo rect:
 * - **Seeds.** A nucleus whose bounding box within the halo rect is at most
 *   `maximumNucleusSizePx` wide and high is a seed. A wider or higher one is
 *   oversize: it grows no cell, and its pixels are blocked, so no neighbour's
 *   cell grows into it. Each nucleus is assumed connected, as this library's
 *   segmenters emit them: pieces sharing one anchor are judged on one box
 *   across them all, which can differ by tile when a piece leaves the halo.
 * - **Growth.** Every pixel that is not blocked belongs to the seed pixel
 *   nearest to it, by the Euclidean distance between pixel centres, when that
 *   distance is at most `radiusPx`; ties go to the seed pixel with the smaller
 *   column, then the smaller row. With `limit` bound, a pixel whose first plane
 *   in that raster is 0 or NaN is blocked. A nucleus's own pixels are its
 *   cell's whatever the limit says, so no cell is empty.
 * - **Propagation growth.** With CellGrowth::Propagation a pixel that is not
 *   blocked belongs instead to the nucleus with the cheapest path to it over
 *   plane 0, the cytoplasm image, when that path costs at most `radiusPx`. A
 *   path steps between 8-neighbours that are not blocked, and a step costs
 *   sqrt(d^2 + (w * dI)^2): d is its length, 1 or sqrt(2), dI the change of
 *   plane 0 along it and w `intensityWeight`, in pixels per unit of plane 0.
 *   A step out of a nucleus's pixel costs d, so the stain within a nucleus's
 *   outline never holds its cell back; stain that falls off outside the
 *   outline is charged, unless `intensityCeiling` is set. With
 *   `intensityCeiling` set, a sample above it counts as the ceiling in dI, and
 *   only there, so stain denser than the ceiling never charges a step while a
 *   paler gap still does.
 *   Where either sample is NaN or infinite the step costs d. A pixel outside
 *   every nucleus with such a sample is blocked; a nucleus's own pixels never
 *   are. Ties go to the nucleus with the smaller packed level-0 anchor. The
 *   weight decides the border between neighbouring cells, which follows a dim
 *   gap at w of about `radiusPx` / (2 * contrast), with contrast the difference
 *   between cytoplasm and gap. It does not stop a cell at the cytoplasm's
 *   edge: that is the job of `limit`, which a path goes around, not across.
 *   A path can pass between blocked pixels that touch only at a corner, so a
 *   limit should be at least 4-connected where it must hold.
 *   Weight 0 leaves the path's length alone, whose cells are octagonal, an
 *   approximation of CellGrowth::Distance and not equal to it.
 * - **One piece per cell.** The cell is the 4-connected set of its nucleus's
 *   pixels that holds the nucleus's anchor pixel; pieces the limit or a
 *   neighbour cut off are dropped. The anchor pixel is the level pixel the
 *   run's tile filter and RasterMask::testLevel0() judge the level-0 anchor by:
 *   per coordinate the largest level ordinate v with llround(v * scale) at or
 *   below the anchor's, so for an anchor stored as this library's segmenters
 *   store it, the nucleus's first pixel. A nucleus whose anchor pixel the
 *   growth gave to another nucleus or to none grows no cell.
 * - **Ownership.** A cell is emitted by the tile whose rect holds its
 *   nucleus's anchor pixel, whole, never as a seam fragment. The run admits it
 *   by that anchor too (Operation::provenanceEdge() is not DerivedFrom), so a
 *   restriction admits a cell exactly when it admits its nucleus.
 * - **Emit.** Each cell is traced, mapped to level 0 and measured over its own
 *   pixels in input planes 0 to 2 (the scene channels behind them, through
 *   OperationContext::sourceInput()), with the measurements of
 *   makeConnectedComponents(). It is tagged with its nucleus's anchor
 *   (OperationContext::emitObject()); provenanceBinding() names `nuclei`, and
 *   provenanceEdge() is EmitEdge::Contains with `containsEdges`, so the run
 *   asserts the nucleus a child of its cell, and EmitEdge::NoEdge without.
 * - **Measurements.** Each cell also carries its compartments, whatever the
 *   measurement selection: its nucleus, the cell's pixels the `nuclei` raster
 *   gives its nucleus's anchor, and its cytoplasm, the rest. That is without
 *   `membraneWidthPx`; with it the rest is cytoplasm and membrane, as the next
 *   item says. `nucleus.area` and `cytoplasm.area` are their pixel counts
 *   times the level scale squared, in MeasurementUnit::SquarePixels (level-0
 *   pixels; `area` stays the cell's). `nucleus.fraction` is `nucleus.area`
 *   over the area of all the cell's pixels, counted the same way,
 *   MeasurementUnit::Dimensionless, exact at any level scale and at most 1;
 *   `area`, the polygon's area, can differ from that by O(perimeter) level-0
 *   pixels at a non-integer level scale, where the polygon's level-0 vertices
 *   are rounded. For each input plane i of the chain (not the scene channels),
 *   `nucleus.plane.<i>.mean`, `cytoplasm.plane.<i>.mean`
 *   and `cell.plane.<i>.mean` are the plane's mean over the compartment, in
 *   MeasurementUnit::Intensity: summed in double in row-major order over the
 *   halo rect, NaN samples skipped and infinite ones counted, the cell's sum
 *   that of its nucleus plus that of its other pixels. A mean is absent when its
 *   compartment has no sample that is not NaN: with `cytoplasm.area` 0 no
 *   `cytoplasm.*` mean is set, and a plane NaN on every nucleus pixel sets no
 *   `nucleus.plane.<i>.mean`. With MeasurementKind::IntensityIntegrated
 *   selected, `nucleus.plane.<i>.integrated`, `cytoplasm.plane.<i>.integrated`
 *   and `cell.plane.<i>.integrated` are those sums times the level scale
 *   squared, absent where the mean is.
 * - **Membrane.** With `membraneWidthPx` W set, the cell has a third
 *   compartment, the membrane, a band inside its boundary: the cell's pixels
 *   outside the nucleus with a pixel that is not the cell's within
 *   dx^2 + dy^2 <= (W + 1/2)^2. Every pixel that is not the cell's counts: a
 *   neighbouring cell's, one growth did not reach, one `limit` blocks, one
 *   beyond the level, and one of a hole inside the cell. At W = 1 the band is
 *   the pixels with such a pixel among their 8 neighbours. The nucleus is never
 *   membrane, also where it touches the boundary. The cytoplasm is then the
 *   cell's pixels in neither, so the `cytoplasm.*` measurements shrink to
 *   those. `membrane.area`, `membrane.plane.<i>.mean` and, with
 *   MeasurementKind::IntensityIntegrated, `membrane.plane.<i>.integrated` are
 *   to the membrane what the others are to their compartments, with the same
 *   units and absent in the same cases; without a width none is set. The
 *   `nucleus.*` and `cell.*` measurements are the same with and without a
 *   width; so is `nucleus.fraction`, whose divisor is always the area of the
 *   whole cell: nucleus, cytoplasm and membrane.
 * - **Completeness.** With `membraneThreshold` T set as well,
 *   `membrane.completeness`, MeasurementUnit::Dimensionless, is the share of
 *   the cell's boundary that is stained, 0 to 1. The membrane's pixels fall
 *   into 36 sectors of 10 degrees around the centroid of the nucleus's pixels.
 *   A sector holds when input plane `membranePlane` has a sample other than NaN
 *   on it, and is stained when the mean of those samples is at or above T; the
 *   completeness is the stained sectors over the holding ones. Sectors that
 *   hold nothing drop out: those where the nucleus itself reaches the boundary,
 *   those whose samples are all NaN and, in a small cell, those that no band
 *   pixel's centre falls into. Those along a cut by `limit`, a neighbour or the
 *   level's edge are judged like any other. It is absent when no sector holds: no membrane pixel, or every one
 *   NaN on that plane; and when the cell has no pixel of its nucleus, which
 *   takes a raster whose anchor is not a pixel of the nucleus.
 *
 * Every pixel of a cell lies within `maximumNucleusSizePx - 1 + radiusPx` of
 * the tile owning it, and each nucleus competing for it has a pixel within
 * `radiusPx` more; a competitor that leaves the halo therefore shows a side of
 * at least `maximumNucleusSizePx + 1` inside it, so every tile judges it
 * oversize alike, and one that does not is judged on its whole box, which
 * makes the cells the same at every tile size. That holds for Propagation
 * growth too: a step never costs less than its length, so a path of cost at
 * most `radiusPx` stays within `radiusPx` of both its ends. The membrane band
 * needs no more halo than the cell itself: it asks only whether a pixel is the
 * cell's, which a pixel beyond the halo never is.
 *
 * The run counts the oversize nuclei (OperationContext::countOversizeObjects()),
 * each by the tile whose rect holds its anchor pixel and only where the run's
 * restriction (OperationContext::mask()) admits that pixel, so the count does
 * not depend on the tile size; the run reports it as
 * Pipeline::oversizeObjectCount(), StageRunner::oversizeObjects() and
 * SlideRunResult::stageOversizeObjects().
 *
 * The output plane holds, for each tile pixel of an emitted cell, the cell's
 * 1-based index among the cells its tile emits, in the order their first
 * pixel in the halo rect is met row by row, and 0 elsewhere.
 *
 * Every tile checks, before it emits anything, that `nuclei` is bound to one
 * `Int64` plane and, when set, that a raster is bound under `limit`; a refusal
 * is InvalidArgumentError naming the operation and the binding. These checks
 * need the run's bindings, which Operation sees only in apply(): they fire on
 * the first tile of a run, failing the run there, not at Pipeline::validate().
 *
 * By name, an unknown key, an absent `radiusPx` or `maximumNucleusSizePx`
 * ("parameter 'radiusPx' is required"), or a value of the wrong type or out
 * of range throws InvalidArgumentError naming the key.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from, `nuclei` is
 * empty ("parameter 'nuclei' must not be empty"), `radiusPx` is outside 1 to
 * 4096 ("parameter 'radiusPx' must be from 1 to 4096"),
 * `maximumNucleusSizePx` is outside 1 to 4096 ("parameter
 * 'maximumNucleusSizePx' must be from 1 to 4096"), `limit` equals `nuclei`
 * ("parameter 'limit' must differ from 'nuclei'"), `growth` is not an
 * enumerator ("parameter 'growth' must be Distance or Propagation"),
 * `intensityWeight` or `intensityCeiling` is set with CellGrowth::Distance
 * ("parameter 'intensityWeight' applies only to Propagation growth", or the
 * same of 'intensityCeiling'), or `membranePlane` or `membraneThreshold` is set
 * without `membraneWidthPx` ("parameter 'membranePlane' applies only with
 * membraneWidthPx", or the same of 'membraneThreshold'); prefixed
 * "segment.expand_cells: ". The operation refuses an input that lacks the
 * plane once its plane count is known ("membranePlane 2 but the input has 1
 * planes", with the same prefix). By name, the ranges the setters check are
 * refused too: "parameter 'membraneWidthPx' must be from 1 to 32", "parameter
 * 'membranePlane' must be from 0 to 2".
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-12, UR-SEG-16, UR-SEG-17
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeExpandCells(const ExpandCellsParameters& parameters);

/**
 * @brief What `segment.tissue_detect` takes tissue to look like.
 * @par Requirements
 * UR-SEG-1
 */
enum class TissueMode : int32_t {
    Brightfield, ///< Saturated colour on a light or grey background: three planes, red, green and blue.
    Fluorescence ///< Signal above a dark background.
};

/**
 * @brief How fluorescence mode of `segment.tissue_detect` chooses the intensity
 * above which a pixel is tissue.
 * @par Requirements
 * UR-SEG-1
 */
enum class TissueThresholdMethod : int32_t {
    Triangle, ///< The triangle method over the whole slide's intensities.
    Fixed     ///< The value given as `intensityThreshold`.
};

/**
 * @brief The parameters of `segment.tissue_detect`, set one by one and passed
 * to makeTissueDetect().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `mode` | string | `Brightfield` | `Brightfield` or `Fluorescence` |
 * | `saturationThreshold` | double | 0.07 | 0 to 1; brightfield only |
 * | `thresholdMethod` | string | `Triangle` (fluorescence) | `Triangle` or `Fixed` |
 * | `intensityThreshold` | double | absent | finite; with `Fixed` only |
 * | `ignoreZeros` | bool | true (with `Triangle`) | with `Triangle` only |
 * | `minimumRegionAreaPx` | int | 0 | at least 0 |
 * | `closingRadiusPx` | int | 2 | 0 to 127 |
 * | `simplifyTolerancePx` | double | 0 (off); recorded only when above 0 | finite, 0 to 64 |
 * | `minimumHoleAreaPx` | int | 0 (keep all); recorded only when above 0 | 0 to 2^53; also the minimum region area |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * `mode` is recorded only in fluorescence mode, and `ignoreZeros` only with
 * fluorescence and `Triangle`, always, so a `Triangle` bag is complete.
 * `saturationThreshold` is refused in fluorescence mode; `thresholdMethod`,
 * `intensityThreshold` and `ignoreZeros` are fluorescence only and refused in
 * brightfield mode; `intensityThreshold` is required with `Fixed` and refused
 * with `Triangle`; `ignoreZeros` is refused with `Fixed`.
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-1, UR-SEG-7
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS TissueDetectParameters {
public:
    /**
     * @brief Creates the default parameters: a saturation threshold of 0.07,
     * no area bound, a closing radius of 2 pixels, the run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters(const TissueDetectParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters(TissueDetectParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& operator=(const TissueDetectParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& operator=(TissueDetectParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    ~TissueDetectParameters();

    /**
     * @brief Sets the mode: brightfield by default.
     *
     * Brightfield records no `mode` key in the parameter bag; fluorescence
     * records it, with `thresholdMethod`.
     * @param mode The mode; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& mode(TissueMode mode);
    /**
     * @brief Sets how fluorescence mode chooses its intensity threshold:
     * triangle by default there.
     *
     * Giving it in brightfield mode is refused by makeTissueDetect().
     * @param method The method; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& thresholdMethod(TissueThresholdMethod method);
    /**
     * @brief Sets the intensity above which a fluorescence pixel is tissue,
     * for the `Fixed` threshold method; required with it and refused otherwise.
     * @param threshold The threshold, finite; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& intensityThreshold(double threshold);
    /**
     * @brief Sets whether the `Triangle` threshold method leaves pixels whose
     * signal is exactly 0 out of its histogram; true by default.
     *
     * Fluorescence with `Triangle` only: giving it in brightfield mode or with
     * `Fixed` is refused by makeTissueDetect(). Zeros left out are background
     * whatever the cut-off. Set it to false only for a slide whose glass is
     * genuinely 0, so that the zeros are the background the cut-off must lie
     * above.
     * @param ignore Whether exact zeros are left out of the histogram.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& ignoreZeros(bool ignore);
    /**
     * @brief Sets the saturation above which a pixel is tissue; 0.07 by
     * default. Brightfield only: giving it in fluorescence mode is refused by
     * makeTissueDetect().
     * @param threshold The threshold, from 0 to 1; checked by
     * makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& saturationThreshold(double threshold);
    /**
     * @brief Sets the smallest area a tissue region may have to be kept, in
     * square level-0 pixels, inclusive; 0 by default (no bound).
     * @param areaPx The bound; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-7
     */
    TissueDetectParameters& minimumRegionAreaPx(int64_t areaPx);
    /**
     * @brief Sets the radius, in pixels of the analysis level, of the disc the
     * tissue mask is closed with; 2 by default, and 0 for no closing.
     *
     * The radius derives the halo, 2 * radius + 1.
     * @param radiusPx The radius, from 0 to 127; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-1
     */
    TissueDetectParameters& closingRadiusPx(int32_t radiusPx);
    /**
     * @brief Sets how far, in pixels of the analysis level, the stored outline
     * of each object may stray from the traced one; 0 by default (the outline
     * as traced, staircase and all).
     *
     * The unit is the one of `closingRadiusPx`, so 1 removes the staircase at
     * every level; the run converts it to level-0 pixels with the analysis
     * level's scale. The value 0 leaves the key out of the parameter bag.
     * @param tolerancePx The tolerance, finite, from 0 to 64; checked by
     * makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-4, UR-SEG-10
     */
    TissueDetectParameters& simplifyTolerancePx(double tolerancePx);
    /**
     * @brief Sets the smallest area a hole of an object may have to be kept,
     * in square level-0 pixels, inclusive; 0 by default (every hole is kept).
     *
     * A hole below the bound is removed from its object, and so is any region
     * of tissue inside it. The bound is also the minimum region area: every
     * object whose area (after its own hole removal, before simplification) is
     * below it is discarded, standalone regions in no hole included. The unit
     * is the one of `minimumRegionAreaPx`, so a bound means the same tissue area
     * at every level. The value 0 leaves the
     * key out of the parameter bag.
     * @param areaPx The bound, from 0 to 2^53; checked by makeTissueDetect().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-4, UR-SEG-10
     */
    TissueDetectParameters& minimumHoleAreaPx(int64_t areaPx);
    /**
     * @brief Names the bound layer the tissue regions go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    TissueDetectParameters& targetLayer(const char* layerName);

private:
    friend struct detail::TissueDetectParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.tissue_detect`: Joint over planes of one type,
 * `Byte`, `UInt16` or `Float32`, halo 2 * `closingRadiusPx` + 1, one `Byte`
 * output plane, producing objects.
 *
 * **Brightfield mode**, the default, takes exactly three planes: a pixel's
 * red, green and blue samples, in any order. A pixel is tissue when its
 * saturation, (max - min) / max over its three samples, exceeds
 * `saturationThreshold`; a pixel whose samples are all 0, as pixels beyond the
 * level are, is background; so is a `Float32` pixel whose maximum is not above
 * 0, or with a NaN sample in any plane.
 *
 * **Fluorescence mode** (`mode` set to `Fluorescence`) takes one or more
 * planes, for example the channels the pipeline selects. A pixel's signal is
 * the maximum over its planes, NaN samples ignored; a pixel is tissue when its
 * signal is strictly above a cut-off. With `thresholdMethod` `Fixed` the
 * cut-off is `intensityThreshold`, in the input's units. With `Triangle`, the
 * default, it comes from a whole-slide pass: the triangle method (Zack, Rogers
 * and Latt, 1977; it equals OpenCV's `THRESH_TRIANGLE` on `Byte`) applied to
 * the histogram of the signal over the analysis level, counting only the
 * pixels the run's mask admits, so the cut-off does not depend on the tile
 * size, the worker count or the tile order. A histogram with nothing counted
 * has no cut-off, and then nothing is tissue. A single counted value v above
 * 0 gives the cut-off v - 1 (all counted pixels are tissue), and a single
 * value 0 finds nothing. The cut-off never falls below the smallest counted
 * value minus 1, so pixels the mask does not admit, such as zeros outside a
 * restriction, are not made tissue by a low cut-off. For `UInt16` whose
 * counted values are all multiples of a step g (8-bit data scaled by 257,
 * say), the triangle is taken on the values divided by g, the greatest common
 * divisor of those counted, and its cut-off multiplied by g: such data gives
 * the 8-bit cut-off times g. When that cut-off is at or above the largest
 * counted value, as for just two values (0 and 1000, say), the triangle is
 * taken on the values undivided instead.
 * With `ignoreZeros`, true by default, pixels whose signal is exactly 0, such
 * as those outside the scanned area, are not counted: they are background
 * whatever the cut-off, which is then at least 0. Counted, zeros that are the
 * histogram's peak pull the cut-off below the glass, and the glass is found as
 * tissue. Set `ignoreZeros` to false only for a slide whose glass is
 * genuinely 0, where the zeros are the background the cut-off must lie above.
 * The step reduction and the floor apply to whatever was counted. Triangle
 * needs `Byte` or `UInt16`; for `Float32` use `Fixed`, or validation throws
 * UnsupportedDataTypeError before any tile runs. In this mode pixels beyond
 * the level, and pixels whose samples are all NaN, are background whatever
 * the cut-off.
 *
 * In both modes the tissue mask is then closed, dilated and then eroded,
 * with a disc of radius `closingRadiusPx` in pixels of the analysis level:
 * the pixels within that Euclidean distance of its centre. The closing
 * bridges gaps and fills holes narrower than the disc, and is exact under
 * tiling: the halo holds every pixel a tile pixel's closed value depends on.
 * Each maximal 4-connected set of closed tissue pixels is one object, its
 * outline and holes traced along pixel edges in level-0 coordinates
 * (UR-SEG-4); an object cut by tile seams is merged from its fragments.
 *
 * Nothing is measured but the geometry: each object has `area` and
 * `perimeter` in level-0 pixels, also as `area.um2` and `perimeter.um` when
 * the scene is calibrated. Holes are kept, unless `minimumHoleAreaPx` removes
 * them. An object whose final area is below `minimumRegionAreaPx` is
 * discarded before it is stored, however it was assembled (UR-SEG-7); the
 * area is in level-0 pixels, so the bound means the same at every analysis
 * level.
 *
 * **Outline rules.** With `simplifyTolerancePx` or `minimumHoleAreaPx` set,
 * each object, once its rings are normalised, goes through these steps in
 * order: (1) every hole whose own area is below `minimumHoleAreaPx` is
 * removed (a hole of exactly the bound is kept); (2) every remaining ring is
 * simplified with the tolerance `simplifyTolerancePx` times the analysis
 * level's scale, in level-0 pixels; (3) `area` and `perimeter`, and their
 * calibrated forms, are measured again from the stored geometry; (4) an object
 * whose final area is below `minimumRegionAreaPx`, or whose area before
 * simplification (after its own hole removal) is below `minimumHoleAreaPx`, is
 * discarded. With both parameters 0 nothing changes
 * and the bag is the one of every earlier version. The consequences:
 * - **Islands.** A region of tissue inside a hole is an object of its own. When
 *   its hole is removed, step 4 discards the island too, as it is smaller than
 *   the hole, and simplification cannot lift it past the bound, which applies
 *   to its area before simplification. An island in a kept hole is unaffected
 *   only if its own area is at least `minimumRegionAreaPx` and its area
 *   before simplification at least `minimumHoleAreaPx`; a smaller one is
 *   discarded by step 4 like any other small object. A standalone region below
 *   `minimumHoleAreaPx` that lies in no hole is discarded as well.
 * - **Restriction.** A later stage restricted to this layer sees the simplified
 *   outline. The restriction is widened by half an analysis-level pixel, so at
 *   a tolerance up to 0.5 nothing traced is lost; above it, tissue in a band
 *   at most `simplifyTolerancePx - 0.5` analysis-level pixels wide along the
 *   traced edge may fall outside it.
 * - **Raster and objects disagree** by up to the tolerance, as the output
 *   plane is the traced mask; the plane also keeps the holes the objects lost.
 * - **Overlap.** Each object is simplified on its own, so regions that touch
 *   or lie within the tolerance of one another may overlap or cross by up to
 *   the tolerance, and summed areas may count the overlap twice.
 * - **Measurements** describe the stored shape, not the traced one.
 *
 * Brightfield mode needs exactly three channels, fluorescence mode at least
 * one: validating a run that gives the operation another number fails with
 * ChannelArityError, and so does its outputPlaneCount() asked for another
 * number.
 *
 * The output plane holds 255 for each closed tissue pixel of the tile and 0
 * elsewhere.
 *
 * **Run it at a coarse analysis level.** Tissue does not need full resolution
 * (PipelineSpec::analysisLevel), and one tissue region may span the level:
 * the run holds its seam fragments until the region is complete, so the
 * memory they take grows with the region's outline at the analysis level.
 *
 * By name, an unknown key, a value of the wrong type or a value out of range
 * throws InvalidArgumentError naming the key, never the value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from or a value is
 * out of its range (the threshold not from 0 to 1, a negative area bound, the
 * radius not from 0 to 127, a tolerance not finite or not from 0 to 64, a hole
 * bound not from 0 to 2^53, the mode or threshold method not an enumerator, an
 * intensity threshold not finite), or a key does not fit the mode:
 * `saturationThreshold` in fluorescence mode, `thresholdMethod`,
 * `intensityThreshold` or `ignoreZeros` in brightfield mode,
 * `intensityThreshold` missing with `Fixed` or given with `Triangle`,
 * `ignoreZeros` given with `Fixed`; the message names the operation and the
 * parameter, never the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-1, UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-7, UR-SEG-10
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeTissueDetect(const TissueDetectParameters& parameters);

/**
 * @brief Where `segment.multiresolution` takes its initial partition, the
 * seeds its regions grow from.
 *
 * Stored in the operation's parameters as its enumerator spelling,
 * `"InternalWatershed"` or `"AuxiliaryRaster"`.
 * @par Requirements
 * UR-SEG-9
 */
enum class PartitionSource : int32_t {
    /// Computed by the operation: a watershed of the bands' gradient flooded
    /// from a lattice of markers `seedScalePx` apart, one seed per marker.
    InternalWatershed,
    /// One seed per distinct value other than -1 of an `Int64` raster bound to
    /// the run under `auxiliaryName`, normally LayerRasterContent::ObjectAnchor
    /// of an earlier stage's objects. Each key should label one connected
    /// region; a partition denser than `seedScalePx` declares is refused, by
    /// two checks per tile: its distinct seeds and its seed-adjacency edges.
    AuxiliaryRaster
};

/**
 * @brief The parameters of `segment.multiresolution`, set one by one and
 * passed to makeMultiresolutionSegmentation().
 *
 * Each setter stores what the operation's parameter bag records under the key
 * of the same name, so the typed factory and the catalog build the same
 * operation from the same bag:
 * | Key | Type | Default | Range |
 * |---|---|---|---|
 * | `scale` | double | 50 | finite, above 0 |
 * | `colourWeight` | double | 0.9 | 0 to 1 |
 * | `compactnessWeight` | double | 0.5 | 0 to 1 |
 * | `bandWeights` | double array | absent: equal weights | each finite and at least 0, the sum above 0; one per input plane |
 * | `partitionSource` | string | `"InternalWatershed"` | a PartitionSource spelling |
 * | `auxiliaryName` | string | `""` | with `AuxiliaryRaster`, the name of a bound raster, not empty |
 * | `seedScalePx` | int | 0: derived from the memory ceiling | 0 (`InternalWatershed` only) or 1 to `maximumMarkerSpacingPx` |
 * | `maximumMarkerSpacingPx` | int | 64 | 1 to 536870911 |
 * | `minimumRegionSizePx` | int | 0: no check | at least 0; when above 0, at least the resolved `seedScalePx` |
 * | `measurements` | string | MeasurementSelection::standard(): `"Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape"` | MeasurementKind spellings separated by commas, without spaces; `IntensityIntegrated` is opt-in |
 * | `targetLayer` | string | absent: the run's only bound layer | the name of a bound layer |
 *
 * Every key but `targetLayer` (absent when empty) and `bandWeights` (absent
 * when not given) is always recorded.
 *
 * A moved-from object may only be assigned to or destroyed.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-9, UR-SEG-5, UR-EXE-2
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS MultiresolutionParameters {
public:
    /**
     * @brief Creates the default parameters: scale 50, colour weight 0.9,
     * compactness weight 0.5, equal band weights, the internal watershed
     * partition with its seed scale derived from the memory ceiling, a marker
     * spacing of 64 pixels, no minimum region size, every measurement, the
     * run's only bound layer.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters();
    /**
     * @brief Copies parameters; the copy shares nothing with the original.
     * @param other The parameters to copy; not moved-from.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters(const MultiresolutionParameters& other);
    /**
     * @brief Moves parameters. The moved-from object may only be assigned to
     * or destroyed.
     * @param other The parameters to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters(MultiresolutionParameters&& other) noexcept;
    /**
     * @brief Replaces these parameters with a copy of others.
     * @param other The parameters to copy; not moved-from.
     * @return These parameters.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& operator=(const MultiresolutionParameters& other);
    /**
     * @brief Replaces these parameters by moving others. The moved-from object
     * may only be assigned to or destroyed.
     * @param other The parameters to move from.
     * @return These parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& operator=(MultiresolutionParameters&& other) noexcept;
    /**
     * @brief Destroys the parameters.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    ~MultiresolutionParameters();

    /**
     * @brief Sets the scale, the bound on the fusion factor: two regions merge
     * only while their fusion factor is below the square of the scale, so
     * larger scales give larger regions; 50 by default.
     * @param scale The scale; checked by makeMultiresolutionSegmentation():
     * finite and above 0.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& scale(double scale);
    /**
     * @brief Sets the weight of colour against shape in the fusion factor,
     * w_colour of Baatz and Schäpe; shape takes 1 - w_colour. 0.9 by default.
     * @param weight The weight; checked by makeMultiresolutionSegmentation():
     * 0 to 1.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& colourWeight(double weight);
    /**
     * @brief Sets the weight of compactness against smoothness within the
     * shape term, w_compactness of Baatz and Schäpe; smoothness takes
     * 1 - w_compactness. 0.5 by default.
     * @param weight The weight; checked by makeMultiresolutionSegmentation():
     * 0 to 1.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& compactnessWeight(double weight);
    /**
     * @brief Sets the weight of each band, the input planes in order, in the
     * colour term; absent by default, which weights every band equally.
     *
     * A band of weight 0 is ignored. The weights must number one per input
     * plane, which validating a run checks through outputPlaneCount().
     * @param weights The weights; may be null only when @p count is 0; copied.
     * Each is checked by makeMultiresolutionSegmentation(): finite and at least
     * 0, with a sum above 0.
     * @param count The number of weights; 0 clears them, leaving the key out of
     * the parameter bag.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p count is negative, @p weights is
     * null with a positive @p count, or these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& bandWeights(const double* weights, int32_t count);
    /**
     * @brief Sets where the initial partition comes from; `InternalWatershed`
     * by default.
     * @param source The source; checked by makeMultiresolutionSegmentation().
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& partitionSource(PartitionSource source);
    /**
     * @brief Names the bound raster the partition is read from with
     * `AuxiliaryRaster`; empty by default, and ignored with
     * `InternalWatershed`.
     *
     * Each key of the raster should label one connected region. A partition
     * denser than `seedScalePx` declares is refused when the run executes, by
     * two checks per tile: its distinct seeds, and the edges between seeds
     * that share a pixel side.
     * @param bindingName The binding's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p bindingName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9
     */
    MultiresolutionParameters& auxiliaryName(const char* bindingName);
    /**
     * @brief Sets the seed scale: the characteristic size, in level pixels, of
     * one region of the initial partition, and the figure the operation's
     * memory grows with; 0 by default.
     *
     * With `InternalWatershed` it is the lattice spacing of the markers, and so
     * sets the seeds' size; 0 lets validating the run derive the finest scale
     * whose state fits the memory ceiling. With `AuxiliaryRaster` it declares
     * the supplied partition's scale, which budgets the memory before a pixel
     * is read, and must be given.
     * @param scalePx The scale; checked by makeMultiresolutionSegmentation():
     * 0 (`InternalWatershed` only) or 1 to `maximumMarkerSpacingPx`.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9, UR-EXE-2
     */
    MultiresolutionParameters& seedScalePx(int32_t scalePx);
    /**
     * @brief Sets the bound on a seed's reach, in level pixels and Chebyshev
     * distance; 64 by default.
     *
     * The bound that makes the internal partition tileable: each seed floods
     * only its ball, the pixels within min(maximumMarkerSpacingPx,
     * 2 * seedScalePx) of its lattice point, and no pixel is refused for lying
     * beyond it. The spacing derives the halo, 2 * spacing + 2, with
     * `InternalWatershed`; with `AuxiliaryRaster` the halo is 1.
     * @param spacingPx The distance; checked by
     * makeMultiresolutionSegmentation(): 1 to 536870911, the bound
     * `segment.watershed` sets with `unreachedForeground` `"Drop"`.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9, UR-SEG-3
     */
    MultiresolutionParameters& maximumMarkerSpacingPx(int32_t spacingPx);
    /**
     * @brief Sets the finest region size, in level pixels, the caller intends
     * to resolve; 0 by default (no check).
     *
     * Not an area filter: the run is refused when it is above 0 and below the
     * seed scale, since no region can be finer than a seed. An explicit seed
     * scale is checked by makeMultiresolutionSegmentation(), a derived one by
     * validating the run.
     * @param sizePx The size; checked by makeMultiresolutionSegmentation():
     * at least 0.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-9, UR-SEG-7
     */
    MultiresolutionParameters& minimumRegionSizePx(int64_t sizePx);
    /**
     * @brief Sets which measurements each region keeps;
     * MeasurementSelection::standard(), every kind but PlaneMean and IntensityIntegrated, by default.
     * @param selection The kinds; may be empty, which keeps none.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When these parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-5
     */
    MultiresolutionParameters& measurements(const MeasurementSelection& selection);
    /**
     * @brief Names the bound layer the regions go to.
     *
     * An empty name, the default, leaves the key out of the parameter bag, and
     * the run then uses its only bound layer; a run binding several layers
     * needs a name.
     * @param layerName The layer's name, UTF-8; not null; copied.
     * @return These parameters, so calls can be chained.
     * @throws InvalidArgumentError When @p layerName is null or these
     * parameters are moved-from.
     * @throws std::bad_alloc When allocation fails; these parameters are then
     * unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-2
     */
    MultiresolutionParameters& targetLayer(const char* layerName);

private:
    friend struct detail::MultiresolutionParametersAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Creates `segment.multiresolution`, the multiresolution segmentation
 * of Baatz and Schäpe: Joint over one to four bands of a uniform type (`Byte`,
 * `Int8`, `UInt16` or `Int16`), a global-context operation, one `Int32` output
 * plane, producing objects.
 *
 * The operation partitions the analysis level into seeds: a watershed of the
 * bands' gradient flooded from a lattice of markers `seedScalePx` apart
 * (`InternalWatershed`), or the regions of a bound `Int64` raster
 * (`AuxiliaryRaster`). A whole-slide pass accumulates each seed's exact
 * integer aggregates (pixel count, per-band sums and sums of squares,
 * perimeter, bounding box) and the length of every boundary two seeds share.
 * Regions then grow by local mutual best fitting: two neighbours merge while
 * the increase in heterogeneity, the fusion factor weighted by `colourWeight`,
 * `compactnessWeight` and `bandWeights`, stays below the square of `scale`.
 * The merged regions are emitted as objects traced along pixel edges in
 * level-0 coordinates, identical at every tile size. The `Shape` measurement
 * kind records the merge's own two shape terms on them, perimeter over the
 * square root of the area and perimeter over the box's perimeter, which for
 * this operation, keeping holes and not simplifying, equal the merge's values
 * to floating-point rounding at an integral level scale, and match them to
 * the rounding of `OperationContext::toLevel0()` otherwise.
 *
 * The halo is 2 * `maximumMarkerSpacingPx` + 2 with `InternalWatershed`,
 * which keeps every marker a seed's pixels may depend on in view, and 1 with
 * `AuxiliaryRaster`. The state the whole-slide pass keeps grows with the seeds
 * the level holds and is declared through accumulatedStateBytesOver(), so a
 * run whose seeds would not fit the memory ceiling is refused before it
 * starts.
 *
 * The measurements are those of makeConnectedComponents(), over the regions'
 * own pixels; only the kinds selected are kept. Holes are kept and no area
 * filter applies. The output plane holds, for each pixel of a region, the
 * region's 1-based index among the regions of its tile, and 0 elsewhere; the
 * index is local to the tile.
 *
 * By name, an unknown key, a value of the wrong type or a value out of range,
 * an unknown measurement kind among them, throws InvalidArgumentError naming
 * the key, never the value.
 * @param parameters The parameters; not moved-from.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p parameters is moved-from, `scale` is not
 * finite or not above 0, a weight is out of its range, the band weights sum to
 * 0, `partitionSource` is not an enumerator, `auxiliaryName` is empty with
 * `AuxiliaryRaster`, `seedScalePx` is negative, 0 with `AuxiliaryRaster` or
 * above `maximumMarkerSpacingPx`, `maximumMarkerSpacingPx` is outside 1 to
 * 536870911, `minimumRegionSizePx` is negative, or it is above 0 and below a
 * seed scale given explicitly. The message names the operation and the
 * parameter, never the value, except the last, which names both values.
 * outputPlaneCount() throws it for fewer than one or more than four planes,
 * and for a plane count other than the number of band weights given.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() and finishObject() may
 * run concurrently on different contexts and objects.
 * @par Requirements
 * UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-ALG-6, UR-ALG-8
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr
makeMultiresolutionSegmentation(const MultiresolutionParameters& parameters);

} // namespace slideio::processor
