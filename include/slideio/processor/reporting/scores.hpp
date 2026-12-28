// Requirements: UR-CLS-2
#pragma once

/**
 * @file scores.hpp
 * @brief ScoreSummary: cell counts per class turned into positivity, H-score and Allred.
 */

#include <slideio/processor/core/export.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

/**
 * @brief The scores of a set of cells, computed from their counts per intensity bin.
 *
 * Immutable apart from assignment. Over the per-bin counts n_b, with N their sum and
 * positive the sum from positiveFrom() up: positivity is positive / N; with four bins,
 * the H-score is the sum of b x 100 x n_b / N and Allred is the proportion score plus
 * the intensity score. The proportion score is 0 without a positive cell, 1 below 1 %,
 * 2 up to 10 %, 3 up to 33 %, 4 up to 66 % and 5 above. The intensity score is the
 * mean bin of the positive cells rounded half up, within 1 to 3, and 0 without a
 * positive cell. With fewer than minimumCells() cells the summary is not scored().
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
     * @brief Returns the Allred score.
     * @return 0 to 8, a whole number; NaN when not scored(), cells() is 0 or bins()
     * is not 4.
     * @throws Nothing.
     * @par Requirements
     * UR-CLS-2
     */
    double allred() const noexcept;
    /**
     * @brief Writes the summary as JSON: bins, positiveFrom, minimumCells, cells,
     * unclassified, counts, positive, then positivity, hScore and allred, each only when
     * it is a number.
     * @param buffer Receives up to capacity - 1 characters and a terminator; may be null.
     * @param capacity The size of buffer; 0 only measures.
     * @return The full length of the JSON, without the terminator.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Requirements
     * UR-CLS-2
     */
    int32_t toJson(char* buffer, int32_t capacity) const;

private:
    class Impl;
    const Impl& view() const noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
