// Requirements: UR-RES-22
#pragma once

/**
 * @file aggregate_query.hpp
 * @brief AggregateQuery, AggregateGroup, AggregateResult and aggregate(): summaries
 * of a selection of objects.
 */

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/export.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/object_query.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

class Store;

namespace detail {
struct AggregateAccess;
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
/**
 * @brief Test seam, not API: sets a function every aggregate() of the process calls after
 * reducing each region of a RegionsOf grouping, before it checks its token.
 * @param hook The function; null, the default, for none.
 * @param state Passed to the hook.
 * @par Thread-safety
 * Not thread-safe: no aggregate() may run meanwhile.
 * @par Requirements
 * UR-RES-22
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS void setAggregateRegionHookForTesting(void (*hook)(void*), void* state);
#endif
} // namespace detail

/**
 * @brief What an aggregate computes for each group.
 * @par Requirements
 * UR-RES-22
 */
enum class Statistic : int32_t {
    Count,         ///< The number of objects; always computed.
    Sum,           ///< The sum of the measurement.
    Mean,          ///< The mean of the measurement.
    StdDev,        ///< The population standard deviation of the measurement.
    Min,           ///< The smallest value of the measurement.
    Max,           ///< The largest value of the measurement.
    Percentile,    ///< The percentiles asked for with AggregateQuery::percentile().
    Histogram,     ///< Counts between the edges given to AggregateQuery::histogram().
    Density,       ///< Objects per unit of the group's area.
    AreaFraction   ///< The share of the group's area the objects cover.
};

/**
 * @brief How an aggregate splits its selection into groups.
 * @par Requirements
 * UR-RES-22
 */
enum class GroupBy : int32_t {
    None,           ///< One group: the whole selection.
    ProducerLabel,  ///< By the label the producing stage gave.
    LabelsOfStage,  ///< By the labels one stage asserted.
    Parent,         ///< By the parent object.
    RegionsOf       ///< By the regions of a layer that hold the object's anchor pixel.
};

/**
 * @brief A fluent description of a summary of a selection of objects.
 *
 * Setters do not validate their input: validate(), which aggregate() calls first,
 * refuses what cannot be computed. After move construction or move assignment the
 * source is a default query.
 * @par Thread-safety
 * ThreadConfined (builder).
 * @par Requirements
 * UR-RES-22
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS AggregateQuery {
public:
    /**
     * @brief Builds a query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery();
    /**
     * @brief Copies a query.
     * @param other The source.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery(const AggregateQuery& other);
    /**
     * @brief Moves. The source is left default-constructed.
     * @param other The source.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery(AggregateQuery&& other) noexcept;
    /**
     * @brief Copy-assigns.
     * @param other The source.
     * @return This object.
     * @throws std::bad_alloc When memory is exhausted; this object is unchanged.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& operator=(const AggregateQuery& other);
    /**
     * @brief Move-assigns. The source is left default-constructed; never swaps.
     * @param other The source.
     * @return This object.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& operator=(AggregateQuery&& other) noexcept;
    /**
     * @brief Destroys the object.
     * @par Requirements
     * UR-RES-22
     */
    ~AggregateQuery();

    /**
     * @brief Sets which objects to summarise; required. The query is copied.
     * A repeated call keeps the last value.
     * @param query The selection.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted; this query is unchanged.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& selection(const ObjectQuery& query);
    /**
     * @brief Names the measurement to summarise. A repeated call keeps the last value.
     * @param name UTF-8 measurement name; null is stored as empty.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& measurement(const char* name);
    /**
     * @brief Asks for a statistic. Count is always computed.
     * @param statistic The statistic.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& statistic(Statistic statistic);
    /**
     * @brief Appends a percentile and asks for Statistic::Percentile.
     * @param p The percentile, 0 to 100.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& percentile(double p);
    /**
     * @brief Sets the histogram's bin edges and asks for Statistic::Histogram. A
     * repeated call keeps the last edges.
     * @param edges The edges, strictly ascending; copied. Null stores no edges.
     * @param count The number of edges, 2 to 1024.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& histogram(const double* edges, int32_t count);
    /**
     * @brief Groups by the producer's label; replaces any grouping.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& groupByProducerLabel();
    /**
     * @brief Groups by the labels a stage asserted; replaces any grouping.
     * @param stage The stage.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& groupByLabelsOf(StageId stage);
    /**
     * @brief Groups by parent object; replaces any grouping.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& groupByParent();
    /**
     * @brief Groups by the regions of a layer whose outline holds the object's anchor
     * pixel; replaces any grouping. Every region gives a group, nested regions each
     * count an object, and the regions are read with the selection's visibility.
     * @param layer The semantic layer whose objects are the regions.
     * @param regions Narrows which objects of the layer are regions; copied.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted; this query is unchanged.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& groupByRegionsOf(LayerId layer, const ObjectQuery& regions = ObjectQuery());
    /**
     * @brief Tells whether objects in no group form a group of their own (the default).
     *
     * Under RegionsOf that group costs memory: aggregate() then keeps one entry for every
     * object a region holds, so as to skip it later. False avoids both the entries and the
     * extra pass over the selection.
     * @param include Whether to report that group.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& includeUngrouped(bool include);
    /**
     * @brief Sets the level-0 pixel size; unset, density and area in square
     * micrometres are NaN.
     * @param size Micrometres per pixel.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& pixelSizeMicrometres(double size);
    /**
     * @brief Takes an object's value from one stage's assertion instead: the value the
     * stage asserted under measurementName(), the producer's measurement ignored. The stage
     * must be visible under the selection's visibility, or the object is unmeasured. A
     * repeated call keeps the last value.
     * @param stage The stage; an invalid id clears it.
     * @return This query.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateQuery& assertedBy(StageId stage);

    /**
     * @brief Tells whether a selection is set.
     * @return True iff selection() was called.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    bool hasSelection() const noexcept;
    /**
     * @brief Returns the selection.
     * @return The selection, a default query if !hasSelection(); valid until the next non-const call.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    const ObjectQuery& selectionValue() const noexcept;
    /**
     * @brief Returns the measurement name.
     * @return The name, "" if none; valid until the next non-const call.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    const char* measurementName() const noexcept;
    /**
     * @brief Tells whether a statistic is asked for.
     * @param statistic The statistic.
     * @return True for Count and for every statistic asked for.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    bool hasStatistic(Statistic statistic) const noexcept;
    /**
     * @brief Returns the number of percentiles.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int32_t percentileCount() const noexcept;
    /**
     * @brief Returns one percentile, in the order added.
     * @param index Zero-based, below percentileCount().
     * @return The percentile.
     * @throws InvalidArgumentError When index is out of range.
     * @par Requirements
     * UR-RES-22
     */
    double percentileAt(int32_t index) const;
    /**
     * @brief Returns the number of histogram edges.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int32_t histogramEdgeCount() const noexcept;
    /**
     * @brief Returns one histogram edge.
     * @param index Zero-based, below histogramEdgeCount().
     * @return The edge.
     * @throws InvalidArgumentError When index is out of range.
     * @par Requirements
     * UR-RES-22
     */
    double histogramEdgeAt(int32_t index) const;
    /**
     * @brief Returns the grouping.
     * @return The grouping; None by default.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    GroupBy groupBy() const noexcept;
    /**
     * @brief Returns the stage of a LabelsOfStage grouping.
     * @return The stage; invalid for any other grouping.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    StageId groupStage() const noexcept;
    /**
     * @brief Returns the layer of a RegionsOf grouping.
     * @return The layer; invalid for any other grouping.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    LayerId groupLayer() const noexcept;
    /**
     * @brief Returns the query narrowing the regions.
     * @return The query, a default query unless RegionsOf; valid until the next non-const call.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    const ObjectQuery& regionsValue() const noexcept;
    /**
     * @brief Tells whether ungrouped objects are reported.
     * @return True by default.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    bool includesUngrouped() const noexcept;
    /**
     * @brief Tells whether a pixel size is set.
     * @return True iff pixelSizeMicrometres() was called.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    bool hasPixelSize() const noexcept;
    /**
     * @brief Returns the pixel size.
     * @return Micrometres per level-0 pixel; 0 if !hasPixelSize().
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double pixelSizeValue() const noexcept;
    /**
     * @brief Tells whether a stage is set with assertedBy().
     * @return True iff the values come from one stage's assertions.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    bool hasAssertedBy() const noexcept;
    /**
     * @brief Returns the stage of assertedBy().
     * @return The stage; invalid if !hasAssertedBy().
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    StageId assertedByValue() const noexcept;

    /**
     * @brief Refuses a query that cannot be computed: no selection; a statistic over values
     * without a measurement; assertedBy() without a measurement; an unknown statistic;
     * Statistic::Percentile without a percentile; a percentile outside 0 to 100;
     * Statistic::Histogram without edges; fewer than 2 or more than 1024 histogram edges, or edges not finite
     * and strictly ascending; a selection with a limit; RegionsOf with a selection
     * polygon or with a regions query naming another layer; a pixel size not finite
     * and positive. What needs the store is checked by aggregate().
     * @throws InvalidArgumentError With text starting "AggregateQuery: " and naming the field.
     * @par Requirements
     * UR-RES-22
     */
    void validate() const;

private:
    class Impl;
    Impl& ensure();
    const Impl& view() const noexcept;
    std::unique_ptr<Impl> impl_; // null only after a move
};

/**
 * @brief The figures of one group of an aggregate.
 *
 * A default group, and a moved-from one, has no objects and no defined value.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-RES-22
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS AggregateGroup {
public:
    /**
     * @brief Builds a group.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateGroup();
    /**
     * @brief Copies a group.
     * @param other The source.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateGroup(const AggregateGroup& other);
    /**
     * @brief Moves. The source is left default-constructed.
     * @param other The source.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateGroup(AggregateGroup&& other) noexcept;
    /**
     * @brief Copy-assigns.
     * @param other The source.
     * @return This object.
     * @throws std::bad_alloc When memory is exhausted; this object is unchanged.
     * @par Requirements
     * UR-RES-22
     */
    AggregateGroup& operator=(const AggregateGroup& other);
    /**
     * @brief Move-assigns. The source is left default-constructed; never swaps.
     * @param other The source.
     * @return This object.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateGroup& operator=(AggregateGroup&& other) noexcept;
    /**
     * @brief Destroys the object.
     * @par Requirements
     * UR-RES-22
     */
    ~AggregateGroup();

    /**
     * @brief Returns the grouping that made this group.
     * @return The grouping.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    GroupBy kind() const noexcept;
    /**
     * @brief Returns the label key of a ProducerLabel or LabelsOfStage group.
     * @return The label; invalid for the ungrouped group and other groupings.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    LabelId label() const noexcept;
    /**
     * @brief Returns the name of label().
     * @return The name, "" when this is not a label group; valid until the group is assigned or destroyed.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    const char* labelName() const noexcept;
    /**
     * @brief Returns the object key of a Parent or RegionsOf group.
     * @return The parent or region; invalid for the ungrouped group and other groupings.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    ObjectId object() const noexcept;
    /**
     * @brief Returns the number of objects.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int64_t count() const noexcept;
    /**
     * @brief Returns the number of objects that have the measurement.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int64_t measured() const noexcept;
    /**
     * @brief Returns the sum of the measurement.
     * @return The sum; 0 when nothing is measured.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double sum() const noexcept;
    /**
     * @brief Returns the mean.
     * @return The mean; NaN when undefined.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double mean() const noexcept;
    /**
     * @brief Returns the population standard deviation.
     * @return The deviation; NaN when undefined.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double stdDev() const noexcept;
    /**
     * @brief Returns the smallest value.
     * @return The minimum; NaN when undefined.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double min() const noexcept;
    /**
     * @brief Returns the largest value.
     * @return The maximum; NaN when undefined.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double max() const noexcept;
    /**
     * @brief Returns the number of percentile values.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int32_t percentileCount() const noexcept;
    /**
     * @brief Returns one percentile value, in the order asked for.
     * @param index Zero-based, below percentileCount().
     * @return The value; NaN when nothing is measured.
     * @throws InvalidArgumentError When index is out of range.
     * @par Requirements
     * UR-RES-22
     */
    double percentileAt(int32_t index) const;
    /**
     * @brief Returns the number of histogram bins.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int32_t binCount() const noexcept;
    /**
     * @brief Returns the count of one bin: values v with edge(index) <= v < edge(index + 1).
     * @param index Zero-based, below binCount().
     * @return The count.
     * @throws InvalidArgumentError When index is out of range.
     * @par Requirements
     * UR-RES-22
     */
    int64_t binAt(int32_t index) const;
    /**
     * @brief Returns the number of values below the first edge.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int64_t belowFirstEdge() const noexcept;
    /**
     * @brief Returns the number of values at or above the last edge.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int64_t aboveLastEdge() const noexcept;
    /**
     * @brief Returns the group's area.
     * @return The area; NaN when the group has no area or no pixel size is set.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double areaSquareMicrometres() const noexcept;
    /**
     * @brief Returns objects per square millimetre.
     * @return The density; NaN when the area is undefined.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double densityPerSquareMillimetre() const noexcept;
    /**
     * @brief Returns the share of the group's area the objects cover.
     *
     * The sum of the objects' "area" measurements, as their producer wrote them in square
     * pixels, over the group's area. An object without that measurement adds 0, so the share
     * is too low when only some of the objects have it.
     * @return The fraction; NaN when the group has no area, or has objects but none with an
     * area measurement; 0 for a group with an area and no objects.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    double areaFraction() const noexcept;

private:
    friend struct detail::AggregateAccess;
    class Impl;
    const Impl& view() const noexcept;
    std::unique_ptr<Impl> impl_; // null only after a move
};

/**
 * @brief The groups of one aggregate.
 *
 * A default result, and a moved-from one, has no group.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-RES-22
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS AggregateResult {
public:
    /**
     * @brief Builds a result.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult();
    /**
     * @brief Copies a result.
     * @param other The source.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult(const AggregateResult& other);
    /**
     * @brief Moves. The source is left default-constructed.
     * @param other The source.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult(AggregateResult&& other) noexcept;
    /**
     * @brief Copy-assigns.
     * @param other The source.
     * @return This object.
     * @throws std::bad_alloc When memory is exhausted; this object is unchanged.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult& operator=(const AggregateResult& other);
    /**
     * @brief Move-assigns. The source is left default-constructed; never swaps.
     * @param other The source.
     * @return This object.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult& operator=(AggregateResult&& other) noexcept;
    /**
     * @brief Destroys the object.
     * @par Requirements
     * UR-RES-22
     */
    ~AggregateResult();

    /**
     * @brief Returns the number of groups.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-RES-22
     */
    int32_t groupCount() const noexcept;
    /**
     * @brief Returns one group.
     * @param index Zero-based, below groupCount().
     * @return The group; valid until the result is assigned or destroyed.
     * @throws InvalidArgumentError When index is out of range.
     * @par Requirements
     * UR-RES-22
     */
    const AggregateGroup& groupAt(int32_t index) const;
    /**
     * @brief Writes the result as one JSON object, UTF-8, no insignificant whitespace.
     *
     * The members, in order: "measurement" (when one was named), "assertedBy" (the stage id,
     * when assertedBy() was set), "groupBy", "statistics", "areaUnit" and "densityUnit" (when
     * the query had a pixel size) and "groups". A group has
     * "key", "count", "measured" and, as asked for, "sum", "mean", "stdDev", "min", "max",
     * "percentiles", "histogram", "areaSquareMicrometres" (with Density or AreaFraction),
     * "densityPerSquareMillimetre" and "areaFraction". A value that is NaN or infinite is left
     * out, and so is "percentiles" when nothing is measured. SDS 03 3.13 shows the form.
     * @param buffer Receives the text and a terminator; null queries the length.
     * @param capacity The buffer capacity in bytes, terminator included. A shorter buffer
     * receives a truncated, terminated text.
     * @return The text length in bytes excluding the terminator.
     * @throws InternalError When serialisation fails.
     * @throws std::bad_alloc When allocation fails.
     * @par Requirements
     * UR-RES-22
     */
    int32_t toJson(char* buffer, int32_t capacity) const;

private:
    friend struct detail::AggregateAccess;
    class Impl;
    const Impl& view() const noexcept;
    std::unique_ptr<Impl> impl_; // null only after a move
};

/**
 * @brief Summarises the objects a query selects.
 *
 * Calls query.validate() first. The objects are read from one snapshot of the store; the
 * regions of a RegionsOf grouping are read in a snapshot taken just before the objects', so a
 * commit between the two can change the objects but not the regions.
 * @param store The store to read.
 * @param query What to summarise.
 * @param token Cancels the call.
 * @return The groups.
 * @throws InvalidArgumentError When the query is refused, by validate() or against the store.
 * @throws CancelledError When the token is cancelled; nothing partial is returned.
 * @throws IoError When the store is closed or cannot be read.
 * @throws InternalError When a stored geometry is corrupt.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * ThreadSafe: may be called from any thread. The query, which is ThreadConfined, must not be
 * changed meanwhile.
 * @par Requirements
 * UR-RES-22
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS AggregateResult
aggregate(Store& store, const AggregateQuery& query,
          const CancellationToken& token = CancellationToken());

} // namespace slideio::processor
