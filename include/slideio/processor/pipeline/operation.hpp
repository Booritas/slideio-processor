// Requirements: UR-EXT-1, UR-EXT-2, UR-EXT-3, UR-EXT-4, UR-ALG-3, UR-ALG-4, UR-IMG-11, UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-11, UR-PIX-12
#pragma once

/**
 * @file operation.hpp
 * @brief The operation contract: ChannelArity, TileRequirement, Halo,
 * IntensityPartial, ObjectFinishContext, OperationContext and Operation.
 */

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/channel_selection.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/raster_mask.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

class ObjectRecord;

namespace detail {
struct OperationContextAccess;
} // namespace detail

/**
 * @brief How an operation consumes the selected channels.
 * @par Requirements
 * UR-ALG-3
 */
enum class ChannelArity : int32_t {
    PerChannel,   ///< Applied independently to each selected channel.
    Joint         ///< Consumes the selected channels together.
};

/**
 * @brief What an operation needs to see of a level to compute one tile.
 *
 * Halo is the ordinary case: a tile plus the declared border. WholeLevel means
 * the operation reads the whole analysis level as one tile, so the framework
 * must check before the run that the level fits the memory budget, using
 * Operation::workingSetBytesPerLevelPixel() and
 * Operation::workingSetBytesPerTile().
 * @par Requirements
 * UR-EXT-3, UR-EXT-4
 */
enum class TileRequirement : int32_t {
    Halo,       ///< A tile grown by the declared Halo.
    WholeLevel  ///< The whole analysis level as a single tile.
};

/**
 * @brief The edge a producer's provenance tags assert (Operation::provenanceEdge()).
 *
 * A tagged object's tag is the packed anchor of an object on the layer bound
 * with the producer's provenance binding (Operation::provenanceBinding()).
 * @par Thread-safety
 * Immutable.
 * @par Requirements
 * UR-SEG-11
 */
enum class EmitEdge : int32_t {
    /// A derived-from edge from the stored object to the tagged one
    /// (EdgeSink::assertDerivedFrom()).
    DerivedFrom,
    /// A parent edge with the tagged object as child and the stored object as
    /// parent (EdgeSink::assertParent()).
    Contains,
    /// No edge: the tag still binds the stored object to the tagged one for
    /// admission, but nothing is asserted.
    NoEdge
};

/**
 * @brief The border context, in level pixels, an operation needs on each side
 * of a tile.
 *
 * A plain data structure (C-2 exception): four widths and no invariant beyond
 * each being non-negative, which uniform() enforces.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-EXT-3
 */
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS Halo {
    // SDS 05 5.1 declares these as one line, `int32_t left, top, right, bottom;`;
    // they are split only so each member carries its own documentation.
    int32_t left;   ///< Width of the left border, in level pixels.
    int32_t top;    ///< Width of the top border, in level pixels.
    int32_t right;  ///< Width of the right border, in level pixels.
    int32_t bottom; ///< Width of the bottom border, in level pixels.
    /**
     * @brief Returns a halo of the same width on every side.
     * @param n The width; must not be negative.
     * @return {n, n, n, n}.
     * @throws InvalidArgumentError When @p n is negative: a negative halo is
     * refused, never clamped.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-EXT-3
     */
    static Halo uniform(int32_t n);
    /**
     * @brief Returns the empty halo.
     * @return {0, 0, 0, 0}.
     * @throws Nothing.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-EXT-3
     */
    static Halo none() noexcept;
    /**
     * @brief Tells whether the halo has no border on any side.
     * @return True when all four widths are zero.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-EXT-3
     */
    bool isEmpty() const noexcept;
};

/**
 * @brief Partial intensity statistics of one channel over one fragment of an
 * object.
 *
 * Carried with a fragment that touches a tile seam, because the pixels are
 * gone by the time the fragment's component closes. Integer count, float sums;
 * partials of one channel are combined by adding counts and sums and taking
 * the extreme minimum and maximum, in canonical fragment order. A plain data
 * structure, exempt from pimpl per C-2.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-3, UR-SEG-5
 */
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS IntensityPartial {
    // SDS 05 5.7 declares the doubles as one line; split only for documentation.
    int64_t count;        ///< Number of samples.
    double  sum;          ///< Sum of the samples.
    double  sumOfSquares; ///< Sum of the squares of the samples.
    double  minimum;      ///< Smallest sample.
    double  maximum;      ///< Largest sample.
    /// The scene channel the samples come from; a negative value -(i + 1)
    /// names the operation's input plane i instead (MeasurementKind::PlaneMean).
    int32_t channel;
};

/**
 * @brief What the framework tells an operation about the run when it finishes
 * one of the operation's objects.
 *
 * A plain data structure, exempt from pimpl per C-2.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-SEG-5, UR-SEG-7
 */
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS ObjectFinishContext {
    double  pixelSizeMicrons; ///< The level-0 pixel size in micrometres; 0 when unknown.
    int32_t level;            ///< The run's analysis level.
    double  levelScale = 1.0; ///< The analysis level's scale, level-0 pixels per level pixel; 1.0 by default.
    /// The packed anchor of the object the record derives from, as the
    /// operation tagged it (OperationContext::emitObject(), the tagged forms of
    /// emitSeamFragment()); -1 when untagged. The first, smallest, of
    /// provenanceTags when there are several.
    int64_t provenance = -1;
    /// The join key the record's seam fragments were merged under; 0 for an
    /// object emitted whole.
    int64_t joinKey = 0;
    /// Every packed anchor the record derives from, ascending and without
    /// duplicates; null when untagged. Valid during the finishObject() call
    /// only. UR-SEG-11, UR-SEG-18.
    const int64_t* provenanceTags = nullptr;
    /// The number of entries of provenanceTags.
    int32_t provenanceTagCount = 0;
};

/**
 * @brief Everything an operation sees of one tile: its pixels, its place on
 * the slide, the sinks it emits into and the run's controls.
 *
 * Only the framework builds one, one per tile; an operation receives it in
 * Operation::apply() and must not keep it beyond that call. Every pointer it
 * hands out is borrowed from the run and valid only during the call.
 * @par Thread-safety
 * ThreadConfined: one context per tile, used by the thread applying it.
 * @par Requirements
 * UR-EXT-1, UR-EXT-3, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationContext {
public:
    /**
     * @brief Destroys the context; it owns nothing the operation can see.
     * @throws Nothing.
     */
    ~OperationContext();
    OperationContext(const OperationContext&) = delete;
    OperationContext& operator=(const OperationContext&) = delete;

    /**
     * @brief Returns the tile's input pixels.
     * @return The view over the halo rect at the analysis level, one plane per
     * selected channel (one plane for a PerChannel operation); a null view
     * when the run supplied none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXT-1, UR-EXT-3
     */
    const BlockView& input() const noexcept;
    /**
     * @brief Returns the tile's pixels as read from the scene, before any
     * operation of the chain transformed them.
     *
     * Same geometry as input(): the halo rect at the analysis level, one
     * plane per selected channel in selection order, whatever the operation's
     * arity, each typed and labelled with its scene channel. An operation
     * measuring the scene's samples under regions it finds in input() reads
     * them here: input() holds what the earlier operations made of them.
     * All zeros when the chain's first operation reads no scene input
     * (Operation::readsSceneInput()): there are then no samples to measure.
     * @return The view; input() itself when the run supplied none, as a call
     * outside a chain does.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-SEG-5, UR-PIX-12
     */
    const BlockView& sourceInput() const noexcept;
    /**
     * @brief Returns the buffer the operation writes its raster result into.
     * @return The view over the tile rect at the analysis level, typed by
     * Operation::outputType(); a null view when the run supplied none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXT-1
     */
    BlockView&       output() noexcept;

    /// Where emitted objects go. Null for operations that produce only
    /// raster output.
    /// @return The sink, or null.
    /// @throws Nothing.
    /// @par Thread-safety
    /// The sink is ThreadSafe; the accessor is ThreadConfined.
    /// @par Requirements
    /// UR-EXT-4
    ObjectSink* objectSink() const noexcept;
    /**
     * @brief Emits a whole object tagged with the object it derives from.
     *
     * As objectSink()->emit(record), except that the tag travels with the
     * record to the run's finishing step (ObjectFinishContext::provenance).
     * The sink this call reaches is the one the context is bound to, the
     * run's tile filter: it gets the list form of ObjectSink::emitTagged()
     * with one tag, or none for -1, and join key 0. The record is filtered as
     * any object emitted through objectSink() is. Once the finishing step has
     * finished it, the pipeline's object sink receives it through the list
     * form of ObjectSink::emitTaggedOwned(), or through emitOwned() for -1; a
     * sink overriding only the single-tag forms is reached through those
     * forms' defaults.
     * @param record The object, read during this call only.
     * @param provenance The packed anchor (ObjectId::anchorPacked()) of the
     * object it derives from, or -1 for none.
     * @throws InternalError When the run has no object sink.
     * @throws ProcessorError What the sink throws.
     * @par Thread-safety
     * ThreadConfined; the sink behind it is ThreadSafe.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    void emitObject(const ObjectRecord& record, int64_t provenance);
    /**
     * @brief As emitObject(const ObjectRecord&, int64_t), for a record the
     * operation gives up.
     *
     * The run filters, normalises and finishes @p record itself rather than
     * a copy of it, so an operation emitting many large objects prefers this
     * form. The sink the context is bound to, the run's tile filter, gets the
     * list form of ObjectSink::emitTaggedOwned(); the pipeline's object sink
     * receives the finished record as for the copying form. @p record is
     * unspecified afterwards.
     * @param record The object, given up.
     * @param provenance The packed anchor (ObjectId::anchorPacked()) of the
     * object it derives from, or -1 for none.
     * @throws InternalError When the run has no object sink.
     * @throws ProcessorError What the sink throws.
     * @par Thread-safety
     * ThreadConfined; the sink behind it is ThreadSafe.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    void emitObject(ObjectRecord&& record, int64_t provenance);
    /**
     * @brief As emitObject(const ObjectRecord&, int64_t), for an object
     * deriving from several objects.
     *
     * The tags are sorted, duplicates and -1 dropped, and the list travels with
     * the record to the run's finishing step
     * (ObjectFinishContext::provenanceTags). The sink this call reaches is the
     * one the context is bound to, the run's tile filter: it gets the list
     * form of ObjectSink::emitTagged(), with join key 0. Once the finishing
     * step has finished the record, the pipeline's object sink receives it
     * through the list form of ObjectSink::emitTaggedOwned(), or through
     * emitOwned() when no tag remains. A producer whose tag decides which tile
     * owns the object must give one tag only.
     * @param record The object, read during this call only.
     * @param tags The packed anchors (ObjectId::anchorPacked()) of the objects
     * it derives from, in any order, read during this call only; may be null
     * when @p count is 0.
     * @param count The number of entries of @p tags.
     * @throws InvalidArgumentError When @p count is negative, or @p tags is
     * null and @p count positive.
     * @throws InternalError When the run has no object sink, or the producer's
     * tag decides ownership and several tags are given.
     * @throws ProcessorError What the sink throws.
     * @par Thread-safety
     * ThreadConfined; the sink behind it is ThreadSafe.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11, UR-SEG-18
     */
    void emitObject(const ObjectRecord& record, const int64_t* tags, int32_t count);
    /**
     * @brief As emitObject(const ObjectRecord&, const int64_t*, int32_t), for a
     * record the operation gives up.
     *
     * The sink the context is bound to, the run's tile filter, gets the list
     * form of ObjectSink::emitTaggedOwned(); the pipeline's object sink
     * receives the finished record as for the copying form. @p record is
     * unspecified afterwards.
     * @param record The object, given up.
     * @param tags The packed anchors (ObjectId::anchorPacked()) of the objects
     * it derives from, in any order, read during this call only; may be null
     * when @p count is 0.
     * @param count The number of entries of @p tags.
     * @throws InvalidArgumentError When @p count is negative, or @p tags is
     * null and @p count positive.
     * @throws InternalError When the run has no object sink, or the producer's
     * tag decides ownership and several tags are given.
     * @throws ProcessorError What the sink throws.
     * @par Thread-safety
     * ThreadConfined; the sink behind it is ThreadSafe.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11, UR-SEG-18
     */
    void emitObject(ObjectRecord&& record, const int64_t* tags, int32_t count);

    /// Where asserted containment goes (UR-RES-5). Null when the run has no
    /// store behind it — a directly-constructed Pipeline — so an operation
    /// that attaches must check before using it.
    ///
    /// The framework does not filter what reaches this sink: unlike
    /// objectSink(), an assertion is passed on as made, whatever its objects'
    /// anchors. An operation must therefore assert edges only for objects it
    /// emits through objectSink() that are anchored in tileRect() and admitted
    /// by mask(), so that every assertion names an object the run stores.
    /// @return The sink, or null.
    /// @throws Nothing.
    /// @par Thread-safety
    /// The sink is ThreadSafe: other tiles call it concurrently. The accessor
    /// is ThreadConfined.
    /// @par Requirements
    /// UR-RES-5
    EdgeSink* edgeSink() const noexcept;

    /// Where an operation attaches a label or a measurement to an object some
    /// earlier stage wrote (`03-storage.md` 3.7). Null on the same terms as
    /// `edgeSink`, and additionally null when the stage declared no
    /// `annotatesLayer`, so an operation that classifies must check.
    ///
    /// The framework does not filter what reaches this sink either. An
    /// operation must attach labels and measurements only to objects anchored
    /// in tileRect() and admitted by mask() (for an object it emits, exactly
    /// those objectSink() keeps), so that an object seen in several tiles'
    /// halos is annotated once, by the tile owning its anchor, and none outside
    /// the restriction is.
    /// @return The sink, or null.
    /// @throws Nothing.
    /// @par Thread-safety
    /// The sink is ThreadSafe: other tiles call it concurrently. The accessor
    /// is ThreadConfined.
    /// @par Requirements
    /// UR-EXT-4
    AnnotationSink* annotationSink() const noexcept;

    /// A raster bound to this run under `name`, covering this tile's halo
    /// rect at the run's analysis level — the same geometry as `input()`.
    /// Null when nothing was bound under that name, so an operation that
    /// wants coarse context must check and degrade rather than assume.
    /// @param name The UTF-8 binding name; null is never bound.
    /// @return The view, or null.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-4
    const BlockView* auxiliary(const char* name) const noexcept;

    /// The layer bound with the raster bound to this run under `name`
    /// (Pipeline::auxiliaryRaster() with a layer): the layer whose objects
    /// the raster draws, and which provenance tags naming this binding refer to.
    /// @param name The UTF-8 binding name; null is never bound.
    /// @return The layer, or an invalid LayerId when nothing was bound under
    /// that name or it was bound without a layer.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-SEG-11
    LayerId auxiliaryLayer(const char* name) const noexcept;

    /// The layer this operation writes, already resolved from its
    /// `targetLayer` parameter against the bindings of the run. Invalid for
    /// operations that produce only raster output.
    /// @return The layer, or an invalid LayerId.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-4
    LayerId targetLayer() const noexcept;

    /**
     * @brief Returns the pyramid level being read.
     * @return The analysis level, 0 for the full resolution.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXT-1
     */
    int32_t level() const noexcept;        // the pyramid level being read

    /// Level coordinates — the space `input()` and `output()` are indexed in,
    /// and the space the declared halo is measured in.
    /// @return The tile rect at the analysis level.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-3
    Rect64 tileRectAtLevel() const noexcept;
    /// The tile rect grown by the halo, at the analysis level; not clipped
    /// to the level, so it can reach beyond it (those pixels read as zero).
    /// @return The halo rect at the analysis level.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-3
    Rect64 haloRectAtLevel() const noexcept;
    /// The whole analysis level, {0, 0, width, height} in level pixels: where
    /// the slide's pixels end, which haloRectAtLevel() can reach beyond. An
    /// operation that must tell a side of its halo rect inside the level from
    /// one beyond it (an object touching the former may be cut off) compares
    /// against it. Empty when the context was built without a run, so the
    /// level is unknown.
    /// @return The level rect at the analysis level, or an empty rect.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-3
    Rect64 levelRectAtLevel() const noexcept;

    /// The same tile in level-0 coordinates, for an operation that needs to
    /// relate itself to slide position.
    /// @return The tile rect in level-0 coordinates, mapped by its edges.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-1
    Rect64 tileRect() const noexcept;
    /// The halo rect in level-0 coordinates, mapped by its edges.
    /// @return The halo rect in level-0 coordinates.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-1
    Rect64 haloRect() const noexcept;

    /// Level to level-0, through the library's single mapping (5.6). Emitted
    /// geometry must be in level-0 coordinates (UR-SEG-4); this is how an
    /// operation working on level pixels gets there.
    /// @return The factor from the analysis level to level 0; at least 1.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-SEG-4
    double  levelScale() const noexcept;
    /// The pixel size of the slide at level 0, in micrometres: the mean of the
    /// scene's x and y resolution when both are positive and agree to within one
    /// part in a million, else 0 (unknown or anisotropic). It is the same at every
    /// analysis level; multiply by levelScale() for the size of a level pixel.
    /// @return The level-0 pixel size in micrometres; 0 when unknown.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-SEG-5
    double pixelSizeMicrons() const noexcept;
    /**
     * @brief Maps a point from the analysis level to level 0.
     * @param levelPoint The point in level coordinates.
     * @return {llround(x * levelScale()), llround(y * levelScale())}, the one
     * mapping every component of the library uses.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-SEG-4
     */
    Point64 toLevel0(Point64 levelPoint) const noexcept;
    /**
     * @brief Maps a polygon from the analysis level to level 0, vertex by
     * vertex through toLevel0(Point64), keeping rings, their order and which
     * are holes.
     * @param levelPolygon The polygon in level coordinates.
     * @return The polygon in level-0 coordinates.
     * @throws InvalidArgumentError When a mapped ring is no longer a valid ring
     * (Polygon::addRing).
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-SEG-4
     */
    Polygon toLevel0(const Polygon& levelPolygon) const;

    /**
     * @brief Returns the channels this run selected.
     * @return The selection; ChannelSelection::all() when the run supplied none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-ALG-3
     */
    const ChannelSelection& channels() const noexcept;
    /**
     * @brief Returns the run's cancellation token, for a long apply() to poll.
     * @return The token; a never-cancelled token when the run supplied none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined; the token itself is ThreadSafe.
     * @par Requirements
     * UR-EXT-4
     */
    const CancellationToken& cancellation() const noexcept;

    /// The run's restriction, rasterised over this tile's halo rect, or null
    /// when the run is unrestricted (5.5). Level coordinates, like `input()`.
    /// At a non-integer level scale, a side whose halo is zero may extend one
    /// pixel further left or up; read it through its own regionAtLevel().
    ///
    /// Consulting it is OPTIONAL for objects. The framework filters what this
    /// operation emits through objectSink() whether or not it is read, so an
    /// operation that ignores it is correct and merely wasteful; an operation
    /// that reads it skips work it would otherwise do and discard. Edge and
    /// annotation assertions are not filtered: an operation making them reads
    /// it (see edgeSink() and annotationSink()). A null mask admits everything.
    /// @return The mask, or null.
    /// @throws Nothing.
    /// @par Thread-safety
    /// ThreadConfined.
    /// @par Requirements
    /// UR-EXT-4
    const RasterMask* mask() const noexcept;
    /**
     * @brief Whether the run keeps an object anchored at a level-0 point that
     * this call emits: the filter's own answer, for an operation that counts
     * by its anchor an object it does not emit.
     *
     * True when tileRect() holds the point (half-open, so exactly one tile of
     * the run does), the run's ROI holds it exactly, and mask() is set at its
     * level pixel: the tests objectSink() applies to an emitted object's own
     * anchor, in that order. An object counted only where this holds is
     * therefore counted by one tile, and only inside the restriction, whatever
     * the tile size. An unrestricted run answers from the tile alone, and so
     * does a context built outside a run.
     * @param anchorLevel0 The point, in level-0 coordinates.
     * @return Whether the run keeps an object anchored there.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    bool admitsAnchor(Point64 anchorLevel0) const noexcept;

    /**
     * @brief Reports objects this call dropped because they were truncated.
     *
     * An operation that drops an object it cannot deliver whole, because the
     * object touches a side of its halo rect that lies inside the level, adds
     * the number it dropped in this call's view of the tile. The run sums the
     * counts over every tile and worker and reports the total as
     * Pipeline::truncatedObjectCount(). The total is therefore a count of
     * dropped tile views, not of distinct objects: each truncated object counts
     * at least once, but an object several tiles see in part may count once per
     * tile that drops it, so the figure depends on the tile size. 0 means
     * nothing was dropped.
     *
     * Only the final pass counts, including a tile a restricted run evaluates
     * on demand (one it skipped, read again to complete an object), which
     * belongs to that pass. A global-context accumulation pass keeps no count:
     * the call is validated and dropped. A lazy read (a block read from
     * Pipeline::asScene()) counts into a total of its own that is discarded,
     * so it never reaches Pipeline::truncatedObjectCount().
     * @param count Objects dropped; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative; the run then
     * fails as any operation error does.
     * @par Thread-safety
     * ThreadSafe: the total is atomic, so an operation may call it from
     * threads of its own.
     * @par Requirements
     * UR-EXT-4
     */
    void countTruncatedObjects(int64_t count);

    /**
     * @brief Reports level pixels this call cleared because no marker reaches them.
     *
     * An operation that, by its own parameters, drops foreground it cannot
     * assign (segment.watershed with unreachedForeground Drop) adds the number
     * of tile pixels it cleared in this call that the run's restriction admits.
     * The run sums the counts over every tile and worker and reports the total
     * as Pipeline::droppedPixelCount(): the dropped pixels inside the run's
     * restriction, each once, independent of the tile size (unlike
     * countTruncatedObjects(), whose figure counts dropped tile views).
     *
     * Keeping it independent of the tile size is shared. The framework sums
     * each evaluated tile's report once, and tile rects are disjoint. The
     * operation counts only pixels of its own tile, never those of its halo,
     * and of those only the ones mask() admits (a null mask admits
     * everything): a restricted run's final pass applies over the whole of
     * every tile it does not skip, and which tiles it skips or evaluates on
     * demand depends on the tile size, so a pixel outside the restriction
     * would otherwise be counted at some tile sizes and not at others. The
     * pixels are still cleared wherever they lie; only the count is
     * restricted. An operation counts nothing when it drops nothing. 0 means
     * nothing was dropped.
     *
     * Only the final pass counts, including a tile a restricted run evaluates
     * on demand (one it skipped, read again to complete an object), which
     * belongs to that pass. The framework evaluates a tile at most once in the
     * final pass, an on-demand one included, so a pixel is never counted twice.
     * A global-context accumulation pass keeps no count: the call is validated
     * and dropped. A lazy read (a block read from Pipeline::asScene()) counts
     * into a total of its own that is discarded, so it never reaches
     * Pipeline::droppedPixelCount().
     * @param count Pixels cleared; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative; the run then
     * fails as any operation error does.
     * @par Thread-safety
     * ThreadSafe: the total is atomic, so an operation may call it from
     * threads of its own.
     * @par Requirements
     * UR-EXT-4, UR-SEG-8
     */
    void countDroppedPixels(int64_t count);
    /**
     * @brief Adds to the run's total of raw objects a refinement removed.
     *
     * For an operation that refines the objects of a bound layer
     * (segment.refine_objects): a selected object its action removed, by an
     * empty chain or by a chain that labelled none of its pixels. The
     * operation counts an object once, in the tile that holds the object's
     * first pixel in row-major order at the analysis level, and only where
     * admitsAnchor() holds for that pixel's level-0 corner, so the total does
     * not depend on the tile size: it is the removed objects whose first
     * pixel lies inside the run's restriction. The pass semantics are those of
     * countDroppedPixels(): only the final pass counts, an accumulation
     * pass validates and drops the call, a lazy read counts into a total
     * of its own. 0 means nothing was removed.
     * @param count Objects removed; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative; the run then
     * fails as any operation error does.
     * @par Thread-safety
     * ThreadSafe: the total is atomic.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    void countRemovedObjects(int64_t count);
    /**
     * @brief Adds to the run's total of selected objects a refinement left
     * whole.
     *
     * A selected object emitted as it was because its pieces absorbed into
     * one or its split failed the neck test (segment.refine_objects), counted
     * once, in the tile holding its first pixel, where admitsAnchor() holds
     * for it, as countRemovedObjects() counts. 0 means every selected object was
     * removed or split.
     * @param count Objects kept whole; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative.
     * @par Thread-safety
     * ThreadSafe: the total is atomic.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    void countKeptWholeObjects(int64_t count);
    /**
     * @brief Adds to the run's total of raw objects a refinement found
     * oversize.
     *
     * A raw object wider or higher than the operation's size
     * (segment.refine_objects, `maximumObjectSizePx`), kept unchanged or
     * left out as the operation's policy says; a policy that fails the run
     * counts nothing. No tile holds such an object whole, so the tile
     * holding its raw anchor counts it, once, where admitsAnchor() holds for
     * that anchor. 0 means no object was oversize.
     * @param count Oversize objects; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative.
     * @par Thread-safety
     * ThreadSafe: the total is atomic.
     * @par Requirements
     * UR-EXT-4, UR-SEG-11
     */
    void countOversizeObjects(int64_t count);
    /**
     * @brief Adds to the run's total of raw objects that disappeared into
     * groups a refinement merged.
     *
     * For a refinement that joins raw objects (segment.refine_objects): a
     * group of two or more members that is not oversize adds its members less
     * one, counted once, by the tile that holds the merged mask's first pixel
     * in row-major order at the analysis level, where admitsAnchor() holds for
     * it, as countRemovedObjects() counts, so the total does not depend on the
     * tile size. 0 means nothing was merged.
     * @param count Objects merged away; not negative. Zero is allowed.
     * @throws InvalidArgumentError When @p count is negative.
     * @par Thread-safety
     * ThreadSafe: the total is atomic.
     * @par Requirements
     * UR-EXT-4, UR-SEG-18
     */
    void countMergedObjects(int64_t count);

    /// Records a fragment touching a tile seam, for cross-tile merging.
    /// Level-0 coordinates, like every emitted polygon.
    /// Equivalent to the four-argument form with no partials.
    /// @param fragment The fragment, in level-0 coordinates.
    /// @param layer The layer the merged object belongs to.
    /// @throws InternalError When the run has no seam merger: an eager run
    /// makes one only when an operation of the chain declares producesObjects().
    /// Where fragments have nowhere to go by design, they are dropped silently
    /// instead: in a lazy read (Pipeline::readBlock(), the scene asScene()
    /// returns) and in a global-context accumulation pass.
    /// @par Thread-safety
    /// ThreadConfined; the merger behind it is ThreadSafe.
    /// @par Requirements
    /// UR-SEG-3, UR-SEG-4
    void emitSeamFragment(const Polygon& fragment, LayerId layer);
    /**
     * @brief Records a fragment touching a tile seam together with its
     * per-channel intensity partials, which the merger combines when the
     * object closes. Equivalent to the five-argument form with join key 0.
     * @param fragment The fragment, in level-0 coordinates.
     * @param layer The layer the merged object belongs to.
     * @param partials One partial per channel, read during this call only;
     * may be null when @p partialCount is 0.
     * @param partialCount Number of partials; not negative.
     * @throws InvalidArgumentError When @p partialCount is negative, or
     * @p partials is null while @p partialCount is positive.
     * @throws InternalError When the run has no seam merger: an eager run
     * makes one only when an operation of the chain declares producesObjects().
     * Where fragments have nowhere to go by design, they are dropped silently
     * instead: in a lazy read (Pipeline::readBlock(), the scene asScene()
     * returns) and in a global-context accumulation pass.
     * @par Thread-safety
     * ThreadConfined; the merger behind it is ThreadSafe.
     * @par Requirements
     * UR-SEG-3, UR-SEG-4
     */
    void emitSeamFragment(const Polygon& fragment, LayerId layer,
                          const IntensityPartial* partials, int32_t partialCount);
    /**
     * @brief Records a fragment touching a tile seam with its intensity
     * partials and the identity of the region it belongs to. Equivalent to
     * the six-argument form with provenance -1.
     *
     * The merger joins two fragments touching across a seam only when their
     * layer and their join key are both equal, so distinct regions that touch
     * across a seam (neighbouring labels of a label raster, neighbouring
     * watershed basins) stay distinct objects. The key must therefore name the
     * region the same way in every tile: a value derived from the region's
     * samples or from level coordinates, never from a tile-local index.
     * Operations whose regions are separated by background use 0, as the
     * other overloads do.
     * @param fragment The fragment, in level-0 coordinates.
     * @param layer The layer the merged object belongs to.
     * @param partials One partial per channel, read during this call only;
     * may be null when @p partialCount is 0.
     * @param partialCount Number of partials; not negative.
     * @param joinKey The region's identity; any value.
     * @throws InvalidArgumentError When @p partialCount is negative, or
     * @p partials is null while @p partialCount is positive.
     * @throws InternalError When the run has no seam merger, as for the
     * four-argument form; fragments are dropped silently where they have
     * nowhere to go by design (a lazy read, a global-context accumulation
     * pass).
     * @par Thread-safety
     * ThreadConfined; the merger behind it is ThreadSafe.
     * @par Requirements
     * UR-SEG-3, UR-SEG-4, UR-SEG-8
     */
    void emitSeamFragment(const Polygon& fragment, LayerId layer,
                          const IntensityPartial* partials, int32_t partialCount, int64_t joinKey);
    /**
     * @brief Records a fragment touching a tile seam, as the five-argument
     * form, tagged with the object it derives from.
     *
     * The merged object carries the tag to the run's finishing step
     * (ObjectFinishContext::provenance) and its object sink
     * (the list form of ObjectSink::emitTaggedOwned()). Every fragment of one
     * object must carry the same tag: fragments that join with different tags are an InternalError
     * of the run, naming the join key. A producer whose provenanceEdge() is
     * not EmitEdge::DerivedFrom has the merged object admitted at the tag's
     * anchor, as emitObject() admits its tagged objects.
     * @param fragment The fragment, in level-0 coordinates.
     * @param layer The layer the merged object belongs to.
     * @param partials One partial per channel, read during this call only;
     * may be null when @p partialCount is 0.
     * @param partialCount Number of partials; not negative.
     * @param joinKey The region's identity; any value.
     * @param provenance The packed anchor (ObjectId::anchorPacked()) of the
     * object it derives from, or -1 for none.
     * @throws InvalidArgumentError When @p partialCount is negative, or
     * @p partials is null while @p partialCount is positive.
     * @throws InternalError When the run has no seam merger, as for the
     * four-argument form, or when the fragment joins one tagged differently.
     * @par Thread-safety
     * ThreadConfined; the merger behind it is ThreadSafe.
     * @par Requirements
     * UR-SEG-3, UR-SEG-4, UR-SEG-8, UR-SEG-11
     */
    void emitSeamFragment(const Polygon& fragment, LayerId layer, const IntensityPartial* partials,
                          int32_t partialCount, int64_t joinKey, int64_t provenance);
    /**
     * @brief As the six-argument form, for an object deriving from several
     * objects.
     *
     * The tags are sorted, duplicates and -1 dropped. Every fragment of one
     * object must carry the same list: fragments that join with different
     * lists are an InternalError of the run, naming the join key. A producer
     * whose tag decides which tile owns the object must give one tag only.
     * @param fragment The fragment, in level-0 coordinates.
     * @param layer The layer the merged object belongs to.
     * @param partials One partial per channel, read during this call only;
     * may be null when @p partialCount is 0.
     * @param partialCount Number of partials; not negative.
     * @param joinKey The region's identity; any value.
     * @param tags The packed anchors (ObjectId::anchorPacked()) of the objects
     * it derives from, in any order, read during this call only; may be null
     * when @p tagCount is 0.
     * @param tagCount The number of entries of @p tags; not negative.
     * @throws InvalidArgumentError When @p partialCount or @p tagCount is
     * negative, or @p partials or @p tags is null while its count is positive.
     * @throws InternalError When the run has no seam merger, as for the
     * four-argument form, when the fragment joins one tagged differently, or
     * when the producer's tag decides ownership and several tags are given.
     * @par Thread-safety
     * ThreadConfined; the merger behind it is ThreadSafe.
     * @par Requirements
     * UR-SEG-3, UR-SEG-4, UR-SEG-8, UR-SEG-11, UR-SEG-18
     */
    void emitSeamFragment(const Polygon& fragment, LayerId layer, const IntensityPartial* partials,
                          int32_t partialCount, int64_t joinKey, const int64_t* tags, int32_t tagCount);

private:
    friend struct detail::OperationContextAccess;
    OperationContext();

    class Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief What validate() has resolved when it gives an operation its one chance to
 * resolve a parameter of its own (seedScalePx of segment.multiresolution).
 *
 * Passed to Operation::resolveForRun() once the analysis level and the grid are laid
 * out and one tile's bytes are known.
 * @par Thread-safety
 * A plain value; ThreadCompatible.
 * @par Requirements
 * UR-EXE-2, UR-EXT-4
 */
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS RunResolution {
    int32_t level;             ///< The analysis level.
    int64_t levelPixels;       ///< The run's region at that level, in pixels: the rect the grid tiles.
    int64_t tileWidth;         ///< The grid's largest tile, in level pixels.
    int64_t tileHeight;        ///< The grid's largest tile, in level pixels.
    /// The sum over the grid's tiles of each tile's area grown by the chain's halo:
    /// validate() charges the run instance accumulatedStateBytesOver() at this figure.
    int64_t haloedPixels;
    /// The largest tile's area grown by the chain's halo: validate() charges the one
    /// more tile instance accumulatedStateBytesOver() at this figure.
    int64_t largestHaloedTileArea;
    /// The operation's input plane count at its chain position: the planeCount
    /// validate() passes to accumulatedStateBytes() and accumulatedStateBytesOver().
    int32_t planeCount;
    /// What this operation's state may take: ceilingBytes() less one tile's bytes and
    /// less every other global-context operation's run-instance and tile-instance
    /// figures, as their declarations stand when this hook is called; never negative.
    /// validate() accepts the run when this operation's
    /// accumulatedStateBytes(planeCount) + accumulatedStateBytesOver(haloedPixels, planeCount)
    /// + accumulatedStateBytes(planeCount) + accumulatedStateBytesOver(largestHaloedTileArea, planeCount)
    /// fits in it.
    int64_t stateBudgetBytes;
};

/**
 * @brief The per-tile computation an operation author writes; the framework
 * supplies tiling, halo, threading, budgeting and emission (UR-EXT-4).
 *
 * The public extension interface: built-in operations implement it with no
 * privileged access to internals (UR-EXT-2). The declaration methods name(),
 * arity(), requiresUniformTypes(), supportedTypes(), halo(), outputType(),
 * tileRequirement(), workingSetBytesPerLevelPixel(), producesObjects(),
 * outputPlaneCount() and workingSetBytesPerTile() are the contract the framework checks before a run
 * starts; they must be constant for the life of the operation. resolveForRun() is
 * the one call that may change parameters() and the state declarations.
 * @par Thread-safety
 * Implementations must be reentrant: apply() is called concurrently on
 * different tiles.
 * @par Requirements
 * UR-EXT-1 to UR-EXT-4, UR-ALG-3, UR-ALG-4, UR-IMG-11, UR-EXE-2
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS Operation {
public:
    /**
     * @brief Destroys the operation.
     * @throws Nothing.
     */
    virtual ~Operation();

    /**
     * @brief Returns the name the catalog resolves the operation by.
     * @return A UTF-8 name, never null, valid for the life of the operation.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-1
     */
    virtual const char*  name() const = 0;
    /**
     * @brief Returns how the operation consumes the selected channels.
     * @return PerChannel or Joint.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-3
     */
    virtual ChannelArity arity() const = 0;
    /**
     * @brief Tells whether a Joint operation needs every selected channel to
     * share one type.
     * @return True when mixed types are refused before the run.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-3
     */
    virtual bool         requiresUniformTypes() const = 0;
    /**
     * @brief Returns the input types the operation computes without narrowing,
     * saturating or losing precision.
     * @return The set; applying the operation to any other type is refused
     * with an error naming the operation and the type.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-IMG-11, UR-ALG-4
     */
    virtual DataTypeSet  supportedTypes() const = 0;
    /**
     * @brief Returns the border context the operation needs on each side of a
     * tile, in level pixels.
     * @return The halo; the framework supplies exactly this much.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-3
     */
    virtual Halo         halo() const = 0;
    /**
     * @brief Returns the type the operation writes for an input type.
     * @param inputType A type in supportedTypes().
     * @return The type of the output planes.
     * @throws Nothing an implementation should let escape.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-IMG-11
     */
    virtual DataType     outputType(DataType inputType) const = 0;

    /// The parameter bag that reconstructs this operation. Must round-trip:
    /// `OperationCatalog::create(name(), parameters())` yields an equivalent
    /// operation. This is what lets a constructed operation be lowered into a
    /// PipelineSpec (5.4) and recorded against a stage (UR-STG-4).
    /// @return The bag, valid for the life of the operation.
    /// @throws Nothing an implementation should let escape.
    /// @par Thread-safety
    /// Must be safe to call concurrently.
    /// @par Requirements
    /// UR-STG-4, UR-EXT-1
    virtual const OperationParameters& parameters() const = 0;

    /**
     * @brief Computes one tile: reads context.input(), writes context.output()
     * and emits objects through the context.
     * @param context The tile's context; valid only during the call.
     * @throws ProcessorError Any subclass, to fail the tile.
     * @par Thread-safety
     * Called concurrently on different tiles; must be reentrant.
     * @par Requirements
     * UR-EXT-1, UR-EXT-4
     */
    virtual void apply(OperationContext& context) = 0;

    // Global-context operations only; default implementations do nothing.
    /**
     * @brief Tells whether the operation needs a whole-slide pass before
     * apply() (accumulate, combine, finalizeAccumulation).
     * @return False by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-4
     */
    virtual bool needsGlobalContext() const;
    /**
     * @brief Accumulates one tile into this operation's state.
     * Does nothing by default.
     *
     * Each tile accumulates into a fresh instance of its own, and that one
     * instance sees every plane of the tile: a PerChannel operation is called
     * once per plane, each call a single-plane input told apart by its
     * planeSourceChannel(); a Joint operation once, with all planes.
     * @param context The tile's context.
     * @throws ProcessorError Any subclass, to fail the run.
     * @par Thread-safety
     * Called on one instance from one thread at a time.
     * @par Requirements
     * UR-EXT-4
     */
    virtual void accumulate(const OperationContext& context);
    /**
     * @brief Merges another instance's accumulated state into this one. Does
     * nothing by default.
     * @param other An operation of the same kind.
     * @throws ProcessorError Any subclass, to fail the run.
     * @par Thread-safety
     * Not concurrent with accumulate() on either operand.
     * @par Requirements
     * UR-EXT-4
     */
    virtual void combine(const Operation& other);
    /**
     * @brief Computes the global result from the combined state, before
     * apply() runs. Does nothing by default.
     * @throws ProcessorError Any subclass, to fail the run.
     * @par Thread-safety
     * Called once, from one thread.
     * @par Requirements
     * UR-EXT-4
     */
    virtual void finalizeAccumulation();
    /**
     * @brief Gives the operation its one chance to resolve a parameter of its own
     * from what validate() has laid out. Does nothing by default.
     *
     * Called once per validate(), on the plan's instance of every operation in chain
     * order, after the analysis level and the grid are laid out and one tile's bytes
     * are known, and before the state declarations (accumulatedStateBytes(),
     * accumulatedStateBytesOver()) are read for the budget check. It is the only call
     * that may change what parameters() and the state declarations return. Every
     * other declaration, halo() and the working sets included, has been read by then
     * and must not change: the grid and one tile's bytes are laid out with them. A
     * value it resolves must be written into the bag, so that
     * `OperationCatalog::create(name(), parameters())` yields an operation that
     * resolves nothing further; the run creates its instances that way.
     * Two operations that both resolve in one chain each see the other's figures as
     * they stand at the call: an operation later in the chain is still unresolved when
     * an earlier one is called. Give all but one of them an explicit value.
     * @param resolution The level, the run's region, the grid's largest tile, the
     * pixels validate() evaluates the state declarations at, and the bytes left for
     * this operation's accumulated state.
     * @throws InvalidArgumentError To refuse the run; validate() then fails with it.
     * @par Thread-safety
     * Called once, from one thread, before any other instance of the run exists.
     * @par Requirements
     * UR-EXE-2, UR-EXT-4
     */
    virtual void resolveForRun(const RunResolution& resolution);

    /**
     * @brief Tells whether the operation is applied per tile with a halo or
     * to the whole analysis level at once.
     * @return TileRequirement::Halo by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-3, UR-EXT-4
     */
    virtual TileRequirement tileRequirement() const;
    /**
     * @brief Returns the operation's own working memory per pixel of the rect
     * one apply() call is given, so the run reserves it with each tile and is
     * refused before it starts when it does not fit the budget.
     *
     * The rect is the tile grown by the halo for a Halo operation, and the
     * analysis level for a WholeLevel operation; a PerChannel operation counts
     * one plane, since it is applied one plane at a time. The figure excludes
     * the input and output blocks the framework already counts, and also
     * covers accumulate() in a global-context pass. Memory that does not scale
     * with the pixels belongs in workingSetBytesPerTile(). A negative figure
     * counts as 0. The figure is an upper bound the reservation trusts: memory
     * an operation allocates beyond what it declares is not covered by the
     * memory ceiling.
     * @return Bytes per pixel; 0 by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-4
     */
    virtual int64_t workingSetBytesPerLevelPixel() const;
    /**
     * @brief Tells whether the operation emits objects, and therefore has a
     * target layer the run resolves from its "targetLayer" parameter.
     * @return False by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXT-4
     */
    virtual bool producesObjects() const;
    /**
     * @brief Returns how many output planes a Joint operation writes for a
     * number of input planes. Not consulted for PerChannel
     * operations, which yield one plane per input plane.
     * @param inputPlaneCount Number of input planes; at least 1.
     * @return @p inputPlaneCount by default.
     * @throws InvalidArgumentError When the operation cannot take
     * @p inputPlaneCount planes, naming the operation; validating a run then
     * fails with it. Nothing by default.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-3
     */
    virtual int32_t outputPlaneCount(int32_t inputPlaneCount) const;
    /**
     * @brief Returns the operation's own working memory per apply() or
     * accumulate() call that does not scale with the tile's pixels: a
     * window's copy, a histogram's bins, a kernel's coefficients.
     *
     * The run reserves it with each tile, together with
     * workingSetBytesPerLevelPixel() over the rect the call is given, and is
     * refused before it starts when it does not fit the budget. Like
     * workingSetBytesPerLevelPixel(), it excludes the input and output blocks
     * the framework counts, and may depend on the parameters. A negative
     * figure counts as 0. The figure is an upper bound the reservation
     * trusts: memory an operation allocates beyond what it declares is not
     * covered by the memory ceiling.
     * @return Bytes per call; 0 by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXE-2, UR-EXT-4
     */
    virtual int64_t workingSetBytesPerTile() const;
    /**
     * @brief Returns, for a global-context operation, the bytes one instance
     * holds between calls: after accumulate() on any number of tiles of
     * @p planeCount planes, and after combine() with any number of instances
     * of the same parameters.
     *
     * It excludes what workingSetBytesPerLevelPixel() and
     * workingSetBytesPerTile() already cover during a call. The run reserves
     * it for the instances it keeps, and is refused before it starts when it
     * does not fit the memory ceiling. A negative figure counts as 0. The
     * figure is an upper bound the reservation trusts: an instance's state
     * beyond its declaration is not covered by the memory ceiling; a
     * global-context operation whose state grows with the level pixels it has
     * seen declares that growth through accumulatedStateBytesOver().
     * @param planeCount Number of planes the operation's input step has;
     * at least 1.
     * @return Bytes per instance; 0 by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXE-2, UR-EXT-4
     */
    virtual int64_t accumulatedStateBytes(int32_t planeCount) const;
    /**
     * @brief Returns, for a global-context operation, the bytes one instance's
     * state grows by beyond accumulatedStateBytes(): after accumulate() on
     * tiles covering @p levelPixels level pixels in all (in any number of
     * tiles, halos included), and after combine() with any instances that
     * together cover that many, of @p planeCount planes.
     *
     * The run charges one tile instance for the grid's largest tile grown by
     * the chain's halo, and the run's instance for the sum of every tile of
     * the grid grown by that halo; validation refuses the run before it
     * starts when the figures do not fit the memory ceiling. A negative
     * figure counts as 0. It must not decrease as @p levelPixels grows. The
     * figure is an upper bound the reservation trusts: state beyond it is not
     * covered by the memory ceiling.
     * @param levelPixels Level pixels the instance's state covers; a negative
     * count counts as 0.
     * @param planeCount Number of planes the operation's input step has;
     * at least 1.
     * @return Bytes per instance beyond accumulatedStateBytes(); 0 by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-EXE-2, UR-EXT-4
     */
    virtual int64_t accumulatedStateBytesOver(int64_t levelPixels, int32_t planeCount) const;
    /**
     * @brief Finishes one of the operation's objects before it reaches the
     * run's object sink.
     *
     * Called once for every object the operation produces, whether it was
     * found whole in one tile or merged from seam fragments, after its rings
     * are normalised and its standard measurements applied, so one rule treats
     * both. It may add or remove measurements, remove hole rings, and replace
     * any ring with a valid ring of a subset of its vertices, provided the
     * polygon stays valid and its anchor (Polygon::anchor(), the topmost-leftmost
     * vertex that is the object's identity) and layer are unchanged.
     * @param record The object, in level-0 coordinates; finished in place.
     * @param context The run's pixel size, analysis level and that level's scale.
     * @return True to keep the object, false to discard it, which the run
     * counts; true by default, leaving the record unchanged.
     * @throws Whatever the implementation throws; the run fails with it.
     * @par Thread-safety
     * Must be reentrant: called concurrently from the threads evaluating
     * tiles and merging fragments.
     * @par Requirements
     * UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-SEG-10
     */
    virtual bool finishObject(ObjectRecord& record, const ObjectFinishContext& context) const;
    /**
     * @brief Tells whether the operation's objects are 8-connected, so that
     * two of its fragments whose pixels meet only diagonally across a seam, at
     * a tile corner or along a seam, belong to one object.
     *
     * The seam merger then links the merged outline taking the sharpest left
     * turn where it touches itself at a point, so an object whose pixels touch
     * diagonally has one outer ring passing twice through that point; the
     * operation's own tracing should do the same, so that objects found in one
     * tile and merged ones agree. Constant for the life of the operation.
     * @return False by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-SEG-3
     */
    virtual bool objectsAreEightConnected() const;
    /**
     * @brief Tells whether finishObject() may change or discard an object.
     *
     * When false, the run passes the operation's objects on without calling
     * finishObject(), and so without copying them. Constant for the life of
     * the operation.
     * @return True by default, so an operation that overrides finishObject()
     * alone is still finished.
     * @throws Nothing.
     * @par Thread-safety
     * Must be reentrant: may be called concurrently.
     * @par Requirements
     * UR-SEG-3, UR-SEG-5, UR-SEG-7
     */
    virtual bool finishesObjects() const;
    /**
     * @brief Names the auxiliary raster binding the operation's provenance
     * tags refer to.
     *
     * A producer tagging its objects (OperationContext::emitObject() or the
     * six-argument emitSeamFragment()) tags each with the packed anchor of an
     * object on the layer bound with this auxiliary raster
     * (Pipeline::auxiliaryRaster() with a layer). A run with an edge sink
     * (Pipeline::edgeSink()) asserts the edge provenanceEdge() names per
     * tagged object it stores (by default a derived-from edge from the stored
     * object to the tagged one), and its validate()
     * refuses a producer naming a binding the run has not bound with a layer,
     * unless its provenanceEdge() is EmitEdge::NoEdge.
     * Without an edge sink, or for a NoEdge producer, nothing is asserted or
     * checked: the binding may be unbound or bound without a layer, and the
     * tags assert no edge. When null, the
     * operation's tags are ignored: they still reach the finishing step and
     * the object sink, but no edge is asserted. Read only for operations that
     * produce objects. Constant for the life of the operation.
     * @return Null by default; otherwise a UTF-8 binding name owned by the
     * operation, valid for its life.
     * @throws Nothing.
     * @par Thread-safety
     * Must be reentrant: may be called concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    virtual const char* provenanceBinding() const;
    /**
     * @brief Names the edge the operation's provenance tags assert.
     *
     * With an edge sink and a provenance binding (provenanceBinding()), the
     * run asserts this edge for each tagged object it stores, after the
     * object flush: EmitEdge::DerivedFrom asserts
     * EdgeSink::assertDerivedFrom(stored, tagged), EmitEdge::Contains asserts
     * EdgeSink::assertParent(tagged, stored) (the tagged object is the child,
     * the stored one its parent), and EmitEdge::NoEdge asserts nothing but
     * still binds the tag for admission: it reaches the finishing step and
     * the object sink as any tag does.
     * Pipeline::provenanceEdgeCount() counts derived-from edges only. Read
     * only for operations that produce objects. Constant for the life of the
     * operation.
     * @return EmitEdge::DerivedFrom by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be reentrant: may be called concurrently.
     * @par Requirements
     * UR-SEG-11
     */
    virtual EmitEdge provenanceEdge() const;
    /**
     * @brief Tells whether the operation reads the scene's pixels.
     *
     * False for an operation that ignores input(). Consulted for the chain's
     * first operation only; the run then allocates a zero-filled input block
     * and decodes nothing. sourceInput() is that block, so such a run refuses a
     * later operation whose `measurements` parameter selects an intensity kind.
     * @return True by default.
     * @throws Nothing.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-PIX-12
     */
    virtual bool readsSceneInput() const;
};
/** @brief Shared ownership of an operation, as the catalog and pipeline hold it. */
using OperationPtr = std::shared_ptr<Operation>;

} // namespace slideio::processor
