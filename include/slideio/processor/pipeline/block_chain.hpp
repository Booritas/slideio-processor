// Requirements: UR-SEG-11, UR-EXT-3, UR-ALG-4
#pragma once

/**
 * @file block_chain.hpp
 * @brief BlockInputs and BlockChain: a chain of catalog operations evaluated on
 * an in-memory block as if the block were a whole level seen by one tile.
 */

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

/**
 * @brief What BlockChain::evaluate() reads: the block's planes and where the
 * block lies.
 *
 * Every pointer is borrowed for the call.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-11
 */
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS BlockInputs {
    /// The planes at the level, exactly over rectAtLevel; required.
    const BlockView* input = nullptr;
    /// The planes operations measure (OperationContext::sourceInput()), exactly
    /// over rectAtLevel; may equal input; null reads as input.
    const BlockView* sourceInput = nullptr;
    /// The block's rect in level coordinates: the level the chain sees.
    Rect64 rectAtLevel{0, 0, 0, 0};
    /// The pyramid level the block was read at.
    int32_t level = 0;
    /// The level-to-level-0 factor of that level (OperationContext::levelScale()).
    double levelScale = 1.0;
    /// The scene's level-0 pixel size in micrometres; 0 when unknown.
    double pixelSizeMicrons = 0.0;
};

/**
 * @brief An ordered chain of catalog operations evaluated on one in-memory
 * block as if the block were a whole level seen by one tile.
 *
 * The chain is built from the "operations" array of a PipelineSpec, in its
 * spelling (fromJson()), or step by step from names and parameters (add()),
 * every operation created through OperationCatalog. evaluate() runs the steps
 * in order on the calling thread exactly as the tile evaluator runs a chain on
 * a tile covering the whole level: the block is the level and the tile, samples
 * beyond it read as zero, and each step sees the halo the later steps need. No
 * mask, no auxiliary raster, no edge or annotation sink: objects a step emits go
 * to a sink that drops them, and its seam fragments are dropped. What the caller
 * consumes is the last step's output; for a segmenter, its Int32 label plane as
 * apply() writes it, before any finishing, so a region its size rules would
 * discard is still labelled.
 *
 * A chain holds no scene, no tiling and no budget: the caller owns the block
 * and declares its memory, from workingSetBytesPerPixel().
 * @par Thread-safety
 * ThreadCompatible to build. Once built, const members may be called
 * concurrently as far as the operations allow (the tile evaluator calls an
 * operation's apply() concurrently on different tiles in the same way). Copies
 * share the operation instances.
 * @par Requirements
 * UR-SEG-11
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS BlockChain {
public:
    /**
     * @brief Builds a chain from the "operations" array of a PipelineSpec's JSON:
     * `[{"name":"...","parameters":{...}},...]`.
     * @param operationsJson The array as UTF-8 JSON text.
     * @return The chain, with one step per element, in order.
     * @throws InvalidArgumentError When the text is null or does not parse, is not
     * an array, is empty ("BlockChain: a chain needs at least one step"), or an
     * element is not an object with a non-empty string "name" and an object
     * "parameters", repeats a member, names an unregistered operation or holds
     * parameters its factory refuses; the message is prefixed "BlockChain: " and,
     * for an element, names its index.
     * @throws InternalError As OperationCatalog::create().
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-11
     */
    static BlockChain fromJson(const char* operationsJson);

    /**
     * @brief Builds an empty chain, which evaluates to nothing.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain();
    /**
     * @brief Copies a chain; the copy shares the operation instances.
     * @param other The chain to copy.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * Safe to call concurrently with const members of @p other.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain(const BlockChain& other);
    /**
     * @brief Moves a chain. The moved-from chain is empty.
     * @param other The chain to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain(BlockChain&& other) noexcept;
    /**
     * @brief Replaces this chain with a copy of another.
     * @param other The chain to copy.
     * @return This chain.
     * @throws std::bad_alloc When memory is exhausted; this chain is then unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain& operator=(const BlockChain& other);
    /**
     * @brief Replaces this chain with another, moved. The moved-from chain is empty.
     * @param other The chain to move from.
     * @return This chain.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain& operator=(BlockChain&& other) noexcept;
    /** @brief Destroys the chain. */
    ~BlockChain();

    /**
     * @brief Appends a step: the operation OperationCatalog::instance() creates
     * from @p name and @p parameters.
     * @param name The operation's catalog name.
     * @param parameters Its parameters.
     * @return This chain.
     * @throws InvalidArgumentError As OperationCatalog::create(); the chain is then
     * unchanged.
     * @throws InternalError As OperationCatalog::create().
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-SEG-11
     */
    BlockChain& add(const char* name, const OperationParameters& parameters);

    /**
     * @brief Checks the chain against an input of @p planeCount planes of
     * @p inputType.
     *
     * Each step, in order: its operation must not need global context, its
     * factory must be deterministic (OperationCatalog::isDeterministic()), a
     * step producing objects must be the last and one of the segmenters that
     * write the region label plane (segment.connected_components or
     * segment.watershed), it must accept the type it
     * receives (OperationCatalog::supportedTypes()), a Joint operation declaring
     * uniform types receives them, and it must declare at least one output
     * plane and an output type with a size. A chain that is not empty must end
     * in such a segmenter. No halo may be negative, and their sum must fit
     * int32. An empty chain passes.
     * @param inputType The type of every input plane.
     * @param planeCount The number of input planes; at least one.
     * @throws InvalidArgumentError At the first refusal, prefixed "BlockChain: step
     * k (name): " naming the step's index and operation (ErrorContext::operationName
     * names the operation too) and followed by the reason; also for a planeCount
     * below one.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    void validate(DataType inputType, int32_t planeCount) const;

    /**
     * @brief Tells whether the chain has no step.
     * @return True for an empty chain.
     * @throws Nothing.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    bool empty() const noexcept;
    /**
     * @brief Returns the number of steps.
     * @return The step count.
     * @throws Nothing.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    int32_t size() const noexcept;

    /**
     * @brief Returns the chain's halo: the sum of its steps' halos, side by side.
     * @return The sum; Halo::none() for an empty chain.
     * @throws InvalidArgumentError When a step declares a negative halo or a side
     * of the sum does not fit int32.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    Halo halo() const;

    /**
     * @brief Returns the type of the last step's planes for @p planeCount input
     * planes of @p inputType.
     * @param inputType The type of every input plane.
     * @param planeCount The number of input planes; at least one.
     * @return The last step's output type; @p inputType for an empty chain.
     * @throws InvalidArgumentError When @p planeCount is below one.
     * @throws Whatever an operation's outputType() or outputPlaneCount() throws.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    DataType outputType(DataType inputType, int32_t planeCount) const;
    /**
     * @brief Returns the number of the last step's planes for @p planeCount input
     * planes.
     * @param planeCount The number of input planes.
     * @return The last step's plane count; @p planeCount for an empty chain.
     * @throws Whatever an operation's outputPlaneCount() throws.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    int32_t outputPlaneCount(int32_t planeCount) const;

    /**
     * @brief Tells whether the last step's operation produces objects.
     * @return True when it does; false for an empty chain.
     * @throws Nothing.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    bool producesObjects() const noexcept;

    /**
     * @brief Returns a bound on the bytes evaluate() holds per pixel of the block
     * grown by halo(), for @p planeCount input planes of @p inputType.
     *
     * The copy of the input grown by the halo, which lives through the chain
     * as every step's source, plus the largest step's figure: its operation's
     * Operation::workingSetBytesPerLevelPixel() (a negative declaration counts
     * as 0) and the bytes per pixel of the planes it reads and writes. The
     * first step reads the copy, counted once; the last writes the caller's
     * @p out, counted all the same. A sourceInput distinct from the input adds
     * a copy of its own planes, which the caller counts. Per-call working sets
     * (Operation::workingSetBytesPerTile()) are not included: see
     * workingSetBytesPerCall(). Saturates at the
     * int64 maximum.
     *
     * The figure is for one evaluation at the given input shape. The caller adds
     * its own block: the planes it hands in as BlockInputs::input and the
     * output it receives in.
     * @param inputType The type of every input plane.
     * @param planeCount The number of input planes.
     * @return The figure; 0 for an empty chain.
     * @throws Whatever an operation's outputType() or outputPlaneCount() throws.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    int64_t workingSetBytesPerPixel(DataType inputType, int32_t planeCount) const;

    /**
     * @brief Returns the scratch the steps declare per evaluation beyond the
     * per-pixel buffers: the largest Operation::workingSetBytesPerTile() of the
     * steps (a negative declaration counts as 0), the steps running one after
     * another.
     *
     * The caller adds it once per evaluation, beside workingSetBytesPerPixel()
     * times the block grown by halo().
     * @return The figure; 0 for an empty chain.
     * @throws Nothing beyond what an operation's workingSetBytesPerTile() throws.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    int64_t workingSetBytesPerCall() const;

    /**
     * @brief Runs the steps in order over the block, writing the last step's
     * output into @p out.
     *
     * The block is the level and the tile: a step's tile is the block grown by
     * the halos of the steps after it and its input that grown by its own halo,
     * with samples beyond the block zero, as a run reads beyond a level. Each
     * step's contexts are built as the tile evaluator builds them, a PerChannel
     * operation getting one per plane. The chain is not validated here. An empty
     * chain returns at once, leaving @p out untouched.
     * @param in The block. in.input is required and, like a non-null
     * in.sourceInput, must be the block's size.
     * @param out Receives the last step's planes over the block: it must hold as
     * many planes, of the types, as the last step writes for in.input's, at the
     * block's size.
     * @param token Checked before each step.
     * @throws InvalidArgumentError When in.input is null or empty, a view's size is
     * not the block's, or @p out does not hold the last step's planes over it.
     * @throws CancelledError When @p token is cancelled before a step.
     * @throws Whatever an operation throws.
     * @par Thread-safety
     * Safe to call concurrently on different blocks as far as the operations allow.
     * @par Requirements
     * UR-SEG-11
     */
    void evaluate(const BlockInputs& in, BlockView& out, const CancellationToken& token) const;

    /**
     * @brief Writes the chain in the spelling fromJson() reads:
     * `[{"name":"...","parameters":{...}},...]`, each step's parameters as
     * OperationParameters::toJson() writes them; `[]` for an empty chain.
     *
     * UTF-8, no insignificant whitespace.
     * @param buffer Receives the text and a terminator; null queries the length.
     * @param capacity The buffer capacity in bytes, terminator included. A
     * shorter buffer receives a truncated, terminated text.
     * @return The text length in bytes excluding the terminator.
     * @throws InternalError When serialisation fails.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    int32_t toJson(char* buffer, int32_t capacity) const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
