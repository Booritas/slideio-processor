// Requirements: UR-CLS-2
#pragma once

/**
 * @file scores.hpp
 * @brief ScoreSummary: cell counts per class turned into positivity, H-score and Allred.
 * scoreSummary() counts the cells of a store and returns one.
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
struct ScoreSummaryAccess;
} // namespace detail

/**
 * @brief The scores of a set of cells, computed from their counts per intensity bin.
 *
 * Immutable apart from assignment. Over the per-bin counts n_b, with N their sum and
 * positive the sum from positiveFrom() up: positivity is positive / N; with four bins,
 * the H-score is the sum of b x 100 x n_b / N and Allred is the proportion score plus
 * the intensity score. The proportion score is 0 without a positive cell, 1 below 1/100,
 * 2 up to 1/10, 3 up to 1/3, 4 up to 2/3 and 5 above; 1/10, 1/3 and 2/3 belong to the
 * band they end. The intensity score is the mean bin of the positive cells rounded half
 * up, within 1 to 3, and 0 without a positive cell. With fewer than minimumCells() cells
 * the summary is not scored().
 * After move construction or move assignment the source is a default summary.
 * @par Thread-safety
 * ThreadCompatible: concurrent const calls are safe.
 * @par Requirements
 * UR-CLS-2
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS ScoreSummary {
public:
    /**
     * @brief Builds an empty summary: no bins, no cells, not scored.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary();
    /**
     * @brief Copies a summary.
     * @param other The source.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary(const ScoreSummary& other);
    /**
     * @brief Moves. The source is left default-constructed.
     * @param other The source.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary(ScoreSummary&& other) noexcept;
    /**
     * @brief Copy-assigns.
     * @param other The source.
     * @return This object.
     * @throws std::bad_alloc When memory is exhausted; this object is unchanged.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary& operator=(const ScoreSummary& other);
    /**
     * @brief Move-assigns. The source is left default-constructed; never swaps.
     * @param other The source.
     * @return This object.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary& operator=(ScoreSummary&& other) noexcept;
    /**
     * @brief Destroys the object.
     * @par Requirements
     * UR-CLS-2
     */
    ~ScoreSummary();

    /**
     * @brief Computes the scores from the counts per bin.
     * @param perBin The number of cells in each bin, bin 0 first; copied.
     * @param bins The number of bins, 2 or 4.
     * @param unclassified The cells that have no bin; reported, not scored.
     * @param positiveFrom The lowest positive bin, at least 1 and below bins.
     * @param minimumCells The fewest classified cells to score; not negative.
     * @return The summary.
     * @throws InvalidArgumentError When bins is not 2 or 4, perBin is null, a count or
     * unclassified is negative, positiveFrom is outside [1, bins), or minimumCells is
     * negative.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe: reads only its arguments.
     * @par Requirements
     * UR-CLS-2
     */
    static ScoreSummary fromCounts(const int64_t* perBin, int32_t bins, int64_t unclassified,
                                   int32_t positiveFrom, int32_t minimumCells);

    /**
     * @brief Returns the number of bins.
     * @return 2 or 4; 0 for a default summary.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int32_t bins() const noexcept;
    /**
     * @brief Returns the lowest positive bin.
     * @return The bin; 0 for a default summary.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int32_t positiveFrom() const noexcept;
    /**
     * @brief Returns the fewest cells that are scored.
     * @return The minimum.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int32_t minimumCells() const noexcept;
    /**
     * @brief Returns the number of cells in one bin.
     * @param bin Zero-based, below bins().
     * @return The count.
     * @throws InvalidArgumentError When bin is negative or at least bins().
     * @par Requirements
     * UR-CLS-2
     */
    int64_t binCount(int32_t bin) const;
    /**
     * @brief Returns the number of classified cells, the sum over the bins.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int64_t cells() const noexcept;
    /**
     * @brief Returns the number of cells that have no bin.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int64_t unclassified() const noexcept;
    /**
     * @brief Returns the number of cells in the bins from positiveFrom() up.
     * @return The count.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    int64_t positive() const noexcept;
    /**
     * @brief Says whether there are enough cells to score: cells() is at least
     * minimumCells(). A default summary is not scored.
     * @return Whether it is scored.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    bool scored() const noexcept;
    /**
     * @brief Returns the share of positive cells.
     * @return 0 to 1; NaN when not scored() or cells() is 0.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    double positivity() const noexcept;
    /**
     * @brief Returns the H-score.
     * @return 0 to 300; NaN when not scored(), cells() is 0 or bins() is not 4.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    double hScore() const noexcept;
    /**
     * @brief Returns the Allred score, the proportion score plus the intensity score.
     *
     * Exactly one third of the cells positive has proportion score 3, exactly two thirds 4.
     * @return 0 to 8, a whole number; NaN when not scored(), cells() is 0 or bins()
     * is not 4.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    double allred() const noexcept;
    /**
     * @brief Returns the name of the classifier stage whose assertions scoreSummary() read.
     * @return A null-terminated UTF-8 string, empty when the summary did not come from
     * scoreSummary(); never null. Valid until the summary is assigned to, moved from or
     * destroyed.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    const char* classifier() const noexcept;
    /**
     * @brief Returns the measurement scoreSummary() read as a cell's bin.
     * @return A null-terminated UTF-8 string, empty when the summary did not come from
     * scoreSummary(); never null. Valid until the summary is assigned to, moved from or
     * destroyed.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    const char* classMeasurement() const noexcept;
    /**
     * @brief Writes the summary as JSON: bins, positiveFrom, minimumCells, cells,
     * unclassified, counts, positive, then positivity, hScore and allred, each only when
     * it is a number, then the strings classifier and classMeasurement, each only when
     * it is not empty.
     * @param buffer Receives up to capacity - 1 characters and a terminator; may be null.
     * @param capacity The size of buffer; 0 only measures.
     * @return The full length of the JSON, without the terminator.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-CLS-2
     */
    int32_t toJson(char* buffer, int32_t capacity) const;

private:
    // Lets scoreSummary() fill classifier() and classMeasurement().
    friend struct detail::ScoreSummaryAccess;
    class Impl;
    const Impl& view() const noexcept;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Counts the selected cells per intensity bin and scores them.
 *
 * One aggregate() pass over a histogram of classMeasurement, as asserted by the stage
 * `classes` and visible under the selection's visibility(). A value v is in bin b when
 * b <= v < b + 1. A selected cell with no such value, or with one below 0 or at or
 * above bins, is unclassified. The summary's minimumCells() is 1. A classifier that
 * has not completed is invisible under StageVisibility::CompletedOnly, so every cell
 * is then unclassified. The summary names `classes` and classMeasurement in
 * classifier() and classMeasurement().
 * @param store The store; read only.
 * @param cells The selection of cells.
 * @param classes The stage whose assertions of classMeasurement are read.
 * @param bins The number of bins, 2 or 4.
 * @param positiveFrom The lowest positive bin, at least 1 and below bins.
 * @param classMeasurement The measurement holding a cell's bin; not empty.
 * @param token Cancels the query.
 * @return The summary.
 * @throws InvalidArgumentError Before the store is read, when bins is not 2 or 4,
 * positiveFrom is outside [1, bins), classMeasurement is null or empty or classes is
 * not a valid id; from aggregate(), when classes is not declared or the selection is
 * refused.
 * @throws CancelledError When the token is cancelled.
 * @throws IoError When the store is closed or cannot be read.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * ThreadSafe: it may run beside other calls on the same store, as aggregate() may.
 * @par Requirements
 * UR-CLS-2
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS ScoreSummary scoreSummary(Store& store, const ObjectQuery& cells,
                                                        StageId classes, int32_t bins,
                                                        int32_t positiveFrom,
                                                        const char* classMeasurement = "class",
                                                        const CancellationToken& token = {});

} // namespace slideio::processor
