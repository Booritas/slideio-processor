// Requirements: UR-RES-2, UR-RES-5, UR-RES-6, UR-EXT-4, UR-SEG-11, UR-SEG-18
#pragma once

/**
 * @file flow.hpp
 * @brief Flow interfaces: object, edge, raster and annotation sinks; object sources
 * and cursors; tile mask and raster sources, including the layer-backed
 * ones.
 */

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/export.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

class RasterMask;

/**
 * @brief Receives the objects a stage produces.
 * @par Thread-safety
 * Each implementation declares its own.
 * @par Requirements
 * UR-RES-2, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS ObjectSink {
public:
    /** @brief Destroys the sink. */
    virtual ~ObjectSink();
    /**
     * @brief Emits one object.
     * @param record The object; copied if retained.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void emit(const ObjectRecord& record) = 0;
    /**
     * @brief Makes everything emitted so far durable or visible.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void flush() = 0;
    /**
     * @brief Returns the number of objects emitted.
     * @return The count.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int64_t emittedCount() const = 0;
    /**
     * @brief Emits one object and tells whether the sink kept it.
     *
     * A sink that may discard an object (a filter, a finishing step) overrides
     * this to say so; the default calls emit() and returns true.
     * @param record The object; copied if retained.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool emitKept(const ObjectRecord& record);
    /**
     * @brief As emitKept(), for a record the caller gives up.
     *
     * The sink may move from @p record or finish it in place, so passing a
     * record on costs no copy of it; the caller must not rely on its state afterwards.
     * The default returns emitKept(record).
     * @param record The object, handed over.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool emitOwned(ObjectRecord&& record);
    /**
     * @brief As emitKept(), with the object's provenance and join key beside it.
     *
     * The tag is not part of the record, which is stored as it is: it travels
     * beside it through the run's filters and finishing step, so that a sink
     * that records derivation can see it. A sink with no use for the tag need
     * not override this; the default returns emitKept(record).
     * @param record The object; copied if retained.
     * @param provenance The packed anchor of the object it derives from, or -1
     * for none.
     * @param joinKey The join key its seam fragments were merged under; 0 for
     * an object emitted whole.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool emitTagged(const ObjectRecord& record, int64_t provenance, int64_t joinKey);
    /**
     * @brief As emitTagged(), for a record the caller gives up.
     *
     * The sink may move from @p record or finish it in place, as emitOwned()
     * allows; the caller must not rely on its state afterwards. The default
     * returns emitTagged(record, provenance, joinKey).
     * @param record The object, handed over.
     * @param provenance The packed anchor of the object it derives from, or -1
     * for none.
     * @param joinKey The join key its seam fragments were merged under; 0 for
     * an object emitted whole.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey);
    /**
     * @brief As emitTagged(const ObjectRecord&, int64_t, int64_t), for an
     * object deriving from several objects.
     *
     * The framework hands tagged objects to a sink through the two list forms
     * only, this one and the list form of emitTaggedOwned(); the single-tag
     * forms are reached only through their defaults. A sink that needs every
     * tag, or the join key of an untagged object, overrides both; only a sink
     * handed directly to SeamMerger receives that key, as the pipeline's
     * finishing step passes untagged objects on with emitOwned(). The default
     * degrades: with one tag it calls the single-tag form, with none it returns
     * emitKept(record), and with two or more it returns emitKept(record), the
     * tags unseen.
     * @param record The object; copied if retained.
     * @param provenance The packed anchors of the objects it derives from,
     * ascending and without duplicates; may be null when @p provenanceCount is
     * 0. Valid during this call only.
     * @param provenanceCount The number of entries of @p provenance.
     * @param joinKey The join key its seam fragments were merged under; 0 for
     * an object emitted whole.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    virtual bool emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t provenanceCount,
                            int64_t joinKey);
    /**
     * @brief As emitTagged(const ObjectRecord&, const int64_t*, int32_t,
     * int64_t), for a record the caller gives up.
     *
     * The sink may move from @p record or finish it in place, as emitOwned()
     * allows; the caller must not rely on its state afterwards. The default
     * calls the single-tag emitTaggedOwned() with one tag, and emitOwned()
     * otherwise.
     * @param record The object, handed over.
     * @param provenance The packed anchors of the objects it derives from,
     * ascending and without duplicates; may be null when @p provenanceCount is
     * 0. Valid during this call only.
     * @param provenanceCount The number of entries of @p provenance.
     * @param joinKey The join key its seam fragments were merged under; 0 for
     * an object emitted whole.
     * @return True when the sink kept the object, false when it discarded it.
     * @throws ProcessorError Implementation-defined.
     * @par Requirements
     * UR-SEG-11, UR-SEG-18
     */
    virtual bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t provenanceCount,
                                 int64_t joinKey);
};

/**
 * @brief Receives containment and derivation edges between existing objects.
 * @par Thread-safety
 * Each implementation declares its own.
 * @par Requirements
 * UR-RES-5, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS EdgeSink {
public:
    /** @brief Destroys the sink. */
    virtual ~EdgeSink();
    /**
     * @brief Asserts that an object is contained in a parent.
     * @param child The child object.
     * @param parent The parent object.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void assertParent(ObjectId child, ObjectId parent) = 0;
    /**
     * @brief Asserts that an object was derived from a primitive.
     * @param derived The derived object.
     * @param primitive The primitive it came from.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void assertDerivedFrom(ObjectId derived, ObjectId primitive) = 0;
    /**
     * @brief Makes every assertion so far durable or visible.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void flush() = 0;
    /**
     * @brief Returns the number of assertions made.
     * @return The count.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int64_t assertedCount() const = 0;
};

/**
 * @brief Receives the tiles of a run's final raster output.
 * @par Thread-safety
 * Implementations must be ThreadSafe: writeTile() is called concurrently from
 * workers.
 * @par Requirements
 * UR-RES-2, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS RasterSink {
public:
    /** @brief Destroys the sink. */
    virtual ~RasterSink();
    /**
     * @brief Writes one tile, in the geometry the view carries. Called once per tile.
     * @param tile The tile.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void writeTile(const BlockView& tile) = 0;
    /**
     * @brief Makes every tile so far durable or visible.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void flush() = 0;
    /**
     * @brief Returns the number of tiles written.
     * @return The count.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int64_t tilesWritten() const = 0;
};

/**
 * @brief Receives additive claims about objects that already exist.
 *
 * An object may carry any number of labels from any number of stages.
 * @par Thread-safety
 * Each implementation declares its own.
 * @par Requirements
 * UR-RES-2, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS AnnotationSink {
public:
    /** @brief Destroys the sink. */
    virtual ~AnnotationSink();
    /**
     * @brief Attaches a label to an existing object without modifying it.
     * @param object The object.
     * @param label The label.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void assertLabel(ObjectId object, LabelId label) = 0;
    /**
     * @brief Attaches a named measurement to an existing object. One stage may
     * assert a given name on a given object once.
     * @param object The object.
     * @param name UTF-8 measurement name.
     * @param value The value.
     * @param unit The unit.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void assertMeasurement(ObjectId object, const char* name, double value,
                                   MeasurementUnit unit) = 0;
    /**
     * @brief Makes every assertion so far durable or visible.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void flush() = 0;
    /**
     * @brief Returns the number of assertions made.
     * @return The count.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int64_t assertedCount() const = 0;
};

/**
 * @brief Iterates the result of an ObjectSource query.
 * @par Thread-safety
 * ThreadConfined.
 * @par Requirements
 * UR-RES-2, UR-RES-6
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS Cursor {
public:
    /** @brief Destroys the cursor. */
    virtual ~Cursor();
    /**
     * @brief Advances to the next object.
     * @return False when the result is exhausted.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool next() = 0;
    /**
     * @brief Returns the current object.
     * @return The record; valid until the next call to next() or close().
     * @throws ProcessorError When there is no current object.
     */
    virtual const ObjectRecord& current() const = 0;
    /**
     * @brief Returns the zero-based position of the current object.
     * @return The position.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int64_t position() const = 0;
    /**
     * @brief Releases the cursor's resources.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void close() = 0;
};
/** @brief Shared handle to a Cursor. */
using CursorPtr = std::shared_ptr<Cursor>;

/**
 * @brief Read access to stored objects, selected by an ObjectQuery.
 *
 * No method materialises a result set (UR-RES-6).
 * @par Thread-safety
 * Each implementation declares its own.
 * @par Requirements
 * UR-RES-2, UR-RES-6, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS ObjectSource {
public:
    /** @brief Destroys the source. */
    virtual ~ObjectSource();
    /**
     * @brief Opens a cursor over the matching objects.
     * @param query The selection.
     * @return The cursor.
     * @throws InvalidArgumentError When the query cannot be honoured.
     */
    virtual CursorPtr query(const ObjectQuery& query) = 0;
    /**
     * @brief Counts the matching objects.
     * @param query The selection.
     * @return The count.
     * @throws InvalidArgumentError When the query cannot be honoured.
     */
    virtual int64_t count(const ObjectQuery& query) const = 0;
    /**
     * @brief Fetches one object by id.
     * @param id The object.
     * @param out Receives the record when found.
     * @return True when the object exists.
     * @throws ProcessorError Implementation-defined.
     */
    virtual bool get(ObjectId id, ObjectRecord& out) const = 0;
};

/**
 * @brief Resolves a region mask one tile at a time.
 * @par Thread-safety
 * Implementations must be ThreadSafe: fillMask() is called concurrently from
 * worker threads.
 * @par Requirements
 * UR-RES-5, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS TileMaskSource {
public:
    /** @brief Destroys the source. */
    virtual ~TileMaskSource();
    /**
     * @brief Fills a mask over the region, level and scale it already carries.
     * Called once per tile.
     * @param out The mask to fill.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void fillMask(RasterMask& out) = 0;
};
/** @brief Shared handle to a TileMaskSource. */
using TileMaskSourcePtr = std::shared_ptr<TileMaskSource>;

/**
 * @brief Makes a mask source backed by the objects of one layer.
 *
 * For each tile it queries `source` for the objects of `layer` intersecting the
 * tile (grown by the dilation, then by one level-0 pixel on each side so that
 * rounding never drops a sliver) and rasterises them, then widens the result by
 * `dilationLevel0Pixels`. The query carries StageVisibility::CompletedOnly, so
 * a restriction never sees a concurrently running stage's partial output.
 *
 * Each fillMask() call allocates a scratch mask of (W + 2r) x (H + 2r) bytes,
 * plus a working buffer of W + 2r times min(H + 2r, 2r + 2) bytes, where W x H
 * is the tile and r = ceil(dilationLevel0Pixels / levelScale) is the radius in
 * level pixels. The dilation is not capped, so a large one at a fine level costs
 * memory quadratic in r on every tile; size it for the level it runs at.
 *
 * The returned source's fillMask() throws InvalidArgumentError for a null
 * mask, a radius r above 2^31 - 1, a dilated region whose coordinates or pixel
 * count overflow int64, or a level-0 query extent outside the supported range;
 * it throws std::bad_alloc when the scratch memory cannot be allocated; it lets
 * ProcessorError and std::bad_alloc from `source` through, and translates any other exception
 * derived from std::exception thrown by `source` to InternalError, with its
 * what() as the cause.
 * @param source The objects; borrowed, must outlive the returned object (C-8).
 * @param layer The layer to read; must be valid.
 * @param dilationLevel0Pixels Widening in level-0 pixels; finite and >= 0.
 * @return The mask source.
 * @throws InvalidArgumentError When `layer` is invalid or the dilation is not
 * finite and >= 0.
 * @par Thread-safety
 * The result is ThreadSafe when `source` is.
 * @par Requirements
 * UR-STG-3, UR-STG-5, UR-EXT-4
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS TileMaskSourcePtr makeLayerMaskSource(ObjectSource& source,
                                                                     LayerId layer,
                                                                     double dilationLevel0Pixels);

/**
 * @brief What a layer-backed raster source writes into its plane.
 * @par Requirements
 * UR-RES-5
 */
enum class LayerRasterContent : int32_t {
    Label,        ///< The covering object's own label id (R11); 0 where none covers or it has none.
    Membership,   ///< 1 inside any object of the layer, 0 outside.
    ObjectAnchor  ///< ObjectId::anchorPacked() of the covering object, written exactly;
                  ///< -1 where none covers. 0 is a valid anchor (an object anchored at
                  ///< (0, 0)), so -1, not 0, means "no object". Objects whose id is
                  ///< invalid (anchor outside the packable range) are skipped.
};

/**
 * @brief Resolves a raster of values one tile at a time.
 * @par Thread-safety
 * Implementations must be ThreadSafe: fillTile() is called concurrently from
 * worker threads.
 * @par Requirements
 * UR-RES-5, UR-EXT-4
 */
class SLIDEIO_PROCESSOR_DATA_EXPORTS TileRasterSource {
public:
    /** @brief Destroys the source. */
    virtual ~TileRasterSource();
    /**
     * @brief Fills a view over the region, level and geometry it already carries.
     * Called once per tile.
     * @param out The view to fill.
     * @throws ProcessorError Implementation-defined.
     */
    virtual void fillTile(BlockView& out) = 0;
    /**
     * @brief Returns the plane type the framework must allocate before fillTile().
     * @return The data type.
     * @throws ProcessorError Implementation-defined.
     */
    virtual DataType planeType() const = 0;
    /**
     * @brief Returns the plane count the framework must allocate before fillTile().
     * @return The number of planes.
     * @throws ProcessorError Implementation-defined.
     */
    virtual int32_t planeCount() const = 0;
};
/** @brief Shared handle to a TileRasterSource. */
using TileRasterSourcePtr = std::shared_ptr<TileRasterSource>;

/**
 * @brief Makes a raster source backed by the objects of one layer.
 *
 * For each tile it queries `source` for the objects of `layer` intersecting the
 * tile's rasterised grid, grown by one level-0 pixel on each side so that
 * rounding never drops a sliver, and rasterises the requested content into
 * plane 0, at the tile's own
 * level. Where objects overlap, the smallest ObjectId wins. The query carries
 * StageVisibility::CompletedOnly. planeCount() is 1; planeType() is Int32 for
 * Label, Byte for Membership and Int64 for ObjectAnchor. Background values:
 * Label and Membership write 0 where no object covers a pixel; ObjectAnchor
 * writes -1 there, because 0 is a valid packed anchor (an object anchored at
 * (0, 0), such as a full-image annotation). Label writes the record's own
 * label, or 0 when it has none. ObjectAnchor writes anchorPacked() exactly and
 * skips records whose id is invalid.
 *
 * The returned source's fillTile() throws InvalidArgumentError when the view
 * lacks plane 0 of planeType(), its scale or origin is unusable, or its
 * level-0 query extent is outside the supported range; it lets
 * ProcessorError and std::bad_alloc from `source` through, and translates any
 * other exception derived from std::exception thrown by `source` to
 * InternalError, with its what() as the cause.
 * @param source The objects; borrowed, must outlive the returned object (C-8).
 * @param layer The layer to read; must be valid.
 * @param content What to write.
 * @return The raster source.
 * @throws InvalidArgumentError When `layer` is invalid or `content` is unknown.
 * @par Thread-safety
 * The result is ThreadSafe when `source` is.
 * @par Requirements
 * UR-STG-3, UR-STG-5, UR-EXT-4
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS TileRasterSourcePtr makeLayerRasterSource(ObjectSource& source,
                                                                         LayerId layer,
                                                                         LayerRasterContent content);

/**
 * @brief Wraps an ObjectSource so every query is merged into a fixed filter.
 *
 * The returned source's query() and count() forward to `inner` the filter's
 * layer, stage, polygon, label, label filter, attachment, measurement bounds
 * and visibility, with the tile query's rectangle intersected with the
 * filter's. The tile query's own layer and visibility are ignored: the
 * filter's win. A tile query without a rectangle keeps the filter's. When the
 * two rectangles do not overlap no object can match, so query() yields an
 * empty cursor and count() returns 0 without touching `inner`. get() forwards
 * to `inner` unchanged. The filter's limit() is not applied: a limit per tile
 * would drop objects at random, so the merged query never carries one.
 * @param inner The objects; borrowed, must outlive the returned object.
 * @param filter The fixed selection; copied. It must name a layer. Any limit() is ignored.
 * @return The filtering source.
 * @throws InvalidArgumentError When `filter` has no layer.
 * @par Thread-safety
 * The result is ThreadSafe when `inner` is.
 * @par Requirements
 * UR-SEG-11, UR-RES-2
 */
SLIDEIO_PROCESSOR_DATA_EXPORTS std::shared_ptr<ObjectSource> makeFilteredObjectSource(ObjectSource& inner,
                                                                                      const ObjectQuery& filter);

} // namespace slideio::processor
