// Requirements: UR-PIX-5, UR-IMG-11, UR-ALG-6, UR-QA-2, UR-QA-3, UR-EXE-1
#pragma once

/**
 * @file threshold.hpp
 * @brief Thresholding operations: ThresholdDirection, AdaptiveMethod, the
 * fixed threshold, the streamed histogram thresholds (Otsu, percentile and
 * multi-class Otsu) and the adaptive threshold.
 */

#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>

namespace slideio::processor {

/**
 * @brief Which side of the threshold is foreground.
 *
 * Stored in an operation's parameters as its enumerator spelling, `"Above"` or
 * `"Below"`.
 * @par Requirements
 * UR-PIX-5
 */
enum class ThresholdDirection : int32_t {
    Above, ///< A sample strictly greater than the threshold is foreground.
    Below  ///< A sample strictly less than the threshold is foreground.
};

/**
 * @brief How the adaptive threshold averages a pixel's window.
 *
 * Stored in an operation's parameters as its enumerator spelling, `"Mean"` or
 * `"Gaussian"`.
 * @par Requirements
 * UR-PIX-5
 */
enum class AdaptiveMethod : int32_t {
    Mean,    ///< Every pixel of the window has equal weight.
    Gaussian ///< Separable Gaussian weights centred on the pixel.
};

/**
 * @brief Creates `pixel.threshold_fixed`: PerChannel, halo none, every input
 * type, output Byte.
 *
 * Each output sample is 255 (foreground) when the input sample lies strictly
 * on the @p direction side of @p value, else 0 (background). A NaN sample is
 * always background. Integer samples are compared exactly, never through a
 * double, so an `Int64` sample of 2^53 + 1 is above a threshold of 2^53.
 *
 * Its parameters are `value` (double; 128.0 when created by name without it)
 * and `direction` (`"Above"` or `"Below"`; `"Above"` by default), and
 * Operation::parameters() always holds both. Creating it by name through
 * OperationCatalog::create with the same values gives equal parameters. By
 * name, an unknown key or a value of the wrong type throws
 * InvalidArgumentError naming the key.
 * @param value The threshold; must be finite.
 * @param direction Which side is foreground.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p value is not finite or @p direction is
 * not an enumerator; the message names the operation and the parameter, never
 * the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() may run concurrently on
 * different contexts.
 * @par Requirements
 * UR-PIX-5, UR-IMG-11, UR-ALG-6
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeFixedThreshold(double value, ThresholdDirection direction);

/**
 * @brief Creates `pixel.threshold_otsu`: PerChannel, halo none, global
 * context, every input type, output Byte.
 *
 * Runs in two passes over the slide or its restriction. The first accumulates
 * one 64-bit histogram per source channel from the samples of each tile rect
 * that the run's mask admits; tiles combine by adding their integer bins, so
 * the result does not depend on the worker count or the tile order. Once all
 * tiles are counted, each channel's threshold bin k* is the smallest k in
 * [0, binCount - 2] maximising w0 * w1 * (m0 - m1)^2 over splits whose two
 * classes are both non-empty, the class means taken over bin indices. When no
 * split has two non-empty classes, k* is the highest non-empty bin. The second
 * pass writes 255 (foreground) or 0 (background) per sample: `Above` makes a
 * bin greater than k* foreground, `Below` a bin less than or equal to it. A
 * sample below the histogram's range counts as bin -1 and one above it as bin
 * binCount; a NaN sample is background, and so is every sample of a channel
 * that counted nothing.
 *
 * The planes of a tile must come from distinct source channels, since each
 * channel has one histogram. A Joint operation that writes several planes from
 * one source channel gives them all that channel: `pixel.colour_convert` from
 * grey to HSV does. Otsu after it throws InvalidArgumentError naming the
 * operation and stating that the source channels must be distinct; within a
 * run this is reported as a TileError naming the operation.
 *
 * Its parameters are `direction` (`"Above"` or `"Below"`; `"Above"` by
 * default) and, only when created by name with a histogram range, the doubles
 * `histogramMinimum` and `histogramMaximum` (finite, the minimum less than the
 * maximum, given together) and the integer `binCount` (2 to 1048576; 256 by
 * default). With a range, the bins divide [histogramMinimum, histogramMaximum]
 * evenly, as Histogram64 does, a sample equal to the maximum falling in the
 * last bin. Without one, `Byte`, `Int8`, `UInt16` and `Int16` get one bin per
 * value of the type, and binCount must not be given; any other type then fails
 * the run, reported as a TileError whose cause is an InvalidArgumentError
 * naming the operation, the type and the missing `histogramMinimum` and
 * `histogramMaximum`. This factory creates the operation without a range, so
 * Operation::parameters() holds `direction` alone; created by name with a
 * range, the bag holds all four keys. By name, an unknown key, a value of the
 * wrong type or a value out of range throws InvalidArgumentError naming the
 * key, never the value.
 * @param direction Which side of the threshold is foreground.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p direction is not an enumerator; the
 * message names the operation and the parameter.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. Each instance accumulates from one thread at a
 * time; once finalised, its apply() may run concurrently on different
 * contexts.
 * @par Requirements
 * UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeOtsuThreshold(ThresholdDirection direction);

/**
 * @brief Creates `pixel.threshold_percentile`: PerChannel, halo none, global
 * context, every input type, output Byte.
 *
 * Runs in two passes over the slide or its restriction, counting one 64-bit
 * histogram per source channel exactly as `pixel.threshold_otsu` does. Once all
 * tiles are counted, with n samples counted in a channel, the target is
 * t = min(n, max(1, ceil(@p percentile * n / 100))) and the channel's threshold
 * bin k* is the smallest bin whose cumulative count is at least t: the
 * empirical quantile, by integer counts. The percentile is converted to a
 * count once, from the percentile at a resolution of 1e-6 percent and in exact
 * integer arithmetic, so the target is exact at every total (a finer percentile
 * is rounded to that resolution); no cumulative fraction is compared. The second pass writes 255
 * (foreground) or 0 (background) per sample: `Above` makes a bin greater than
 * k* foreground, `Below` a bin less than or equal to it. A sample below the
 * histogram's range counts as bin -1 and one above it as bin binCount; a NaN
 * sample is background, and so is every sample of a channel that counted
 * nothing.
 *
 * Bin-boundary caveat: the rule works on bins, not on sample values. k* is the
 * bin that holds the quantile, so every sample in that bin falls on the
 * `Below` side whatever its value within the bin. With one bin per value
 * (`Byte`, `Int8`, `UInt16`, `Int16` without a range) the bin is the value and
 * the result is the exact empirical quantile; with a range, the quantile is
 * resolved to the bin width. At percentile 100 `Above` makes only samples
 * above the histogram's range foreground, and at 0 the lowest counted bin is
 * the `Below` side.
 *
 * The planes of a tile must come from distinct source channels, as for
 * `pixel.threshold_otsu`, with the same error.
 *
 * Its parameters are `percentile` (a finite double from 0 to 100; 50 by
 * default), `direction` (`"Above"` or `"Below"`; `"Above"` by default) and,
 * only when created by name with a histogram range, the doubles
 * `histogramMinimum` and `histogramMaximum` (finite, the minimum less than the
 * maximum, given together) and the integer `binCount` (2 to 1048576; 256 by
 * default), with the meaning they have for `pixel.threshold_otsu`; without a
 * range, any type other than `Byte`, `Int8`, `UInt16` and `Int16` fails the
 * run. This factory creates the operation without a range, so
 * Operation::parameters() holds `percentile` and `direction`. By name, an
 * unknown key, a value of the wrong type or a value out of range throws
 * InvalidArgumentError naming the key, never the value.
 * @param percentile The share of counted samples, in percent, at or below the
 * threshold bin.
 * @param direction Which side of the threshold is foreground.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p percentile is not finite or outside
 * [0, 100], or @p direction is not an enumerator; the message names the
 * operation and the parameter.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. Each instance accumulates from one thread at a
 * time; once finalised, its apply() may run concurrently on different
 * contexts.
 * @par Requirements
 * UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makePercentileThreshold(double percentile, ThresholdDirection direction);

/**
 * @brief Creates `pixel.threshold_multi_otsu`: PerChannel, halo none, global
 * context, every input type, output Byte.
 *
 * Runs in two passes over the slide or its restriction, counting one 64-bit
 * histogram per source channel exactly as `pixel.threshold_otsu` does. Once all
 * tiles are counted, each channel's histogram is split into @p classes
 * contiguous, non-empty classes, numbered from one, by boundaries
 * b_1 < ... < b_{classes-1}: boundary b_j is the first bin of class j + 1. The
 * boundaries maximise the sum over the classes of (sum of i * count_i)^2 /
 * (sum of count_i), i the bin index: the between-class variance up to a
 * constant. The sums are formed in double in ascending bin order, the classes'
 * terms added right-nested, score(class 1) + (score(class 2) + (...)). Ties are
 * broken per suffix, not over the whole set: at each step the search keeps the
 * smallest boundary among those whose score of the remaining classes is
 * exactly the largest, with no tolerance. The channel's threshold bin is
 * k* = b_cut - 1, the last bin before boundary @p cut, that is the last bin of
 * class @p cut; classes 1 to @p cut are the `Below` side. With @p classes 2
 * the rule is
 * `pixel.threshold_otsu`'s own, so @p cut 1 gives its k* bit for bit. For 3 to
 * 5 classes over more than 1024 bins, a boundary may fall only at the end of a
 * group of ceil(binCount / 1024) consecutive bins, and maps back to that
 * group's last bin; the class sums still use the original bin indices. With
 * fewer non-empty bins (groups) than @p classes, as many classes as there are
 * non-empty ones are used, and when @p cut then exceeds the last boundary, k*
 * is the highest non-empty bin, so `Above` makes every counted sample
 * background. The second pass writes 255 (foreground) or 0 (background) per
 * sample: `Above` makes a bin greater than k* foreground, `Below` a bin less
 * than or equal to it. A sample below the histogram's range counts as bin -1
 * and one above it as bin binCount; a NaN sample is background, and so is
 * every sample of a channel that counted nothing.
 *
 * The planes of a tile must come from distinct source channels, as for
 * `pixel.threshold_otsu`, with the same error.
 *
 * Its parameters are `classes` (an integer from 2 to 5; 3 by default), `cut`
 * (an integer from 1 to classes - 1; classes - 1, the top boundary, by
 * default, following `classes` when created by name without it), `direction`
 * (`"Above"` or `"Below"`; `"Above"` by default) and, only when created by
 * name with a histogram range, the doubles `histogramMinimum` and
 * `histogramMaximum` and the integer `binCount`, with the meaning they have
 * for `pixel.threshold_otsu`; without a range, any type other than `Byte`,
 * `Int8`, `UInt16` and `Int16` fails the run. This factory creates the
 * operation without a range, so Operation::parameters() holds `classes`,
 * `cut` and `direction`. By name, an unknown key, a value of the wrong type or
 * a value out of range throws InvalidArgumentError naming the key, never the
 * value.
 * @param classes The number of classes, from 2 to 5.
 * @param cut The boundary that becomes the threshold, from 1 to
 * @p classes - 1; classes 1 to @p cut are the `Below` side.
 * @param direction Which side of the threshold is foreground.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p classes is outside 2 to 5, @p cut is
 * outside 1 to @p classes - 1, or @p direction is not an enumerator; the
 * message names the operation and the parameter, never the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. Each instance accumulates from one thread at a
 * time; once finalised, its apply() may run concurrently on different
 * contexts.
 * @par Requirements
 * UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeMultiOtsuThreshold(int32_t classes, int32_t cut,
                                                                     ThresholdDirection direction);

/**
 * @brief Creates `pixel.threshold_adaptive`: PerChannel, halo blockSize / 2 on
 * every side, every input type except `Int64` and `UInt64`, output Byte.
 *
 * Each pixel's threshold is T = W - @p offset, where W is the average of the
 * blockSize x blockSize window centred on it. `Mean` gives every window pixel
 * equal weight: the window sum divided by blockSize^2. `Gaussian` uses the
 * separable weights exp(-d^2 / (2 sigma^2)) for d from -blockSize / 2 to
 * blockSize / 2, with sigma = 0.3 * ((blockSize - 1) / 2 - 1) + 0.8,
 * normalised to sum 1. The output sample is 255 (foreground) when the input
 * sample is strictly greater than T (`Above`) or strictly less (`Below`), else
 * 0 (background). A NaN sample, or a NaN anywhere in the window, makes the
 * pixel background. Window pixels beyond the level read as zero.
 *
 * Every pixel is computed from its own window alone, in double and in one fixed
 * order: for each window row top to bottom, its weighted sum left to right,
 * then those row sums weighted top to bottom. No running sum is carried from a
 * neighbouring pixel, so the result does not depend on the tiling. The 64-bit
 * integer types are refused because their window sums are not exact in double;
 * every other type's samples are, so integer comparisons are exact.
 *
 * Its parameters are `method` (`"Mean"` or `"Gaussian"`; `"Mean"` by default),
 * `blockSize` (an odd integer from 3 to 1025; 11 by default), `offset` (a
 * finite double; 2.0 by default) and `direction` (`"Above"` or `"Below"`;
 * `"Above"` by default), and Operation::parameters() always holds all four.
 * Creating it by name through OperationCatalog::create with the same values
 * gives equal parameters. By name, an unknown key, a value of the wrong type or
 * a value out of range throws InvalidArgumentError naming the key, never the
 * value.
 * @param method How the window is averaged.
 * @param blockSize The window's width and height; odd, from 3 to 1025.
 * @param offset Subtracted from the window average; must be finite.
 * @param direction Which side of the threshold is foreground.
 * @return The operation, never null.
 * @throws InvalidArgumentError When @p method or @p direction is not an
 * enumerator, @p blockSize is even or outside 3 to 1025, or @p offset is not
 * finite; the message names the operation and the parameter, never the value.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() may run concurrently on
 * different contexts.
 * @par Requirements
 * UR-PIX-5, UR-QA-2, UR-ALG-6
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeAdaptiveThreshold(AdaptiveMethod method, int32_t blockSize,
                                                                    double offset, ThresholdDirection direction);

} // namespace slideio::processor
