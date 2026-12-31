// Requirements: UR-SEG-3, UR-QA-2, UR-QA-3, UR-SEG-11
#pragma once

/**
 * @file seam_merger.hpp
 * @brief SeamMerger: joins the fragments of objects cut by tile seams into
 * whole objects and emits them as their neighbourhoods complete.
 */

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/tile_grid.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct SeamMergerAccess;
} // namespace detail

// IntensityPartial is declared in operation.hpp.

/**
 * @brief Joins the fragments of objects that cross tile seams into whole
 * objects, measures them and emits them.
 *
 * Operations emit an object that touches a seam of the tile grid as a
 * fragment, in level-0 coordinates, with one IntensityPartial per channel. A
 * fragment's seam contacts are the stretches of its boundary lying on a seam
 * line; two fragments in the tiles on either side of a seam, of the same
 * layer and the same join key, belong to one object when their contacts on
 * that seam overlap with positive length. Touching at a single point (a
 * corner) does not join: objects are 4-connected. On a layer whose producer
 * declares its objects 8-connected (Operation::objectsAreEightConnected(),
 * which the executor passes on), two fragments of different tiles, of the
 * same join key, that share a boundary vertex on a seam line, at a tile
 * corner or along a seam, also join: their pixels meet diagonally there.
 * Joining is exact, in integers, with no tolerance. The join key names the
 * region a fragment belongs to (OperationContext::emitSeamFragment()), so
 * distinct regions touching across a seam, such as neighbouring labels, stay
 * distinct objects; fragments of a different key never join, however they
 * touch.
 *
 * A fragment expects the tile on the other side of each of its contacts, and
 * on an 8-connected layer every other tile touching one of its seam vertices
 * (at a tile corner, the diagonal tile too). An
 * object (a connected set of fragments) closes when every tile holding one of
 * its fragments and every tile one of them expects has been reported complete
 * through notifyTileComplete(); it does not wait for the rest of the grid. A
 * closed object is merged into one polygon (one outer ring, then its holes,
 * normalised as object operations emit them), measured with
 * applyStandardMeasurements() from that polygon and the fragments' partials
 * combined in canonical fragment order (ascending fragment anchor, y then x,
 * ties by tile index, never arrival or completion order), checked against the
 * run's restriction by its anchor, and emitted. Its identifier follows from
 * its layer and the anchor of the merged polygon (ObjectRecord::id()), so it
 * is the one a single-tile run would give the same object, whatever order
 * fragments arrive and tiles complete in. Floating-point sums are combined in
 * that canonical order, so measurements do not depend on the worker count.
 *
 * Merged objects are emitted from the thread calling notifyTileComplete() or
 * resolve(), outside the merger's lock, so two threads completing tiles emit
 * concurrently: the sink must be ThreadSafe, as every object sink of a run is.
 *
 * Peak memory is the fragments of open objects plus the largest single merged
 * polygon, plus about 50 bytes of joining bookkeeping for every fragment ever
 * recorded, kept until the merger is destroyed; neither of the last two is
 * reserved in the budget. largestComponentFragmentCount() reports the largest
 * object met.
 * Each fragment held in memory reserves its bytes in the run's memory budget (16
 * per ring point, one IntensityPartial per partial, and 64 more), given back
 * when its object closes or the merger is destroyed. When the budget is short,
 * the fragments of the objects that opened first are written to one scratch
 * file, `seam-<32 random lowercase hex digits>.bin` in the scratch directory,
 * until the new fragment fits; if it still does not, the new fragment is
 * written out itself. addFragment() never waits for memory: the memory still
 * taken may be held by the very tile emitting the fragment, so waiting could
 * never end. A fragment larger than the whole budget goes to the file
 * directly. Fragments written out are read back when their object
 * closes; joining, closing and the results are the same as when everything
 * stays in memory. spilledFragmentCount() and spilledBytes() report the
 * writing; the file is removed when the merger is destroyed, on failure too.
 * @par Thread-safety
 * ThreadSafe.
 * @par Requirements
 * UR-SEG-3, UR-QA-2, UR-QA-3
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS SeamMerger {
public:
    /// `scratchDirectory` is where fragments spill. Must exist and be
    /// writable; the merger owns every file it creates there and removes
    /// them on destruction.
    ///
    /// The merger keeps a copy of the run's tile grid and shares the run's
    /// memory budget.
    /// @param scratchDirectory UTF-8 path of an existing directory.
    /// @throws InvalidArgumentError When @p budget or @p scratchDirectory is
    /// null, or @p scratchDirectory is not an existing directory, a path that
    /// cannot be formed from it (not UTF-8, say) included.
    /// @throws std::bad_alloc When memory is exhausted.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    SeamMerger(const TileGrid&, MemoryBudgetPtr,
               const char* scratchDirectory);
    /// Destroys the merger and every fragment still held, closed or not,
    /// releases the memory reserved for them and removes the scratch file.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Not concurrently with any other member.
    /// @par Requirements
    /// UR-SEG-3
    ~SeamMerger();

    /** @brief Deleted: a merger is not copyable (nor movable). */
    SeamMerger(const SeamMerger&) = delete;
    /** @brief Deleted: a merger is not copy-assignable (nor move-assignable). */
    SeamMerger& operator=(const SeamMerger&) = delete;

    /// Records a fragment touching a tile boundary. Called from worker
    /// threads, in any order.
    ///
    /// The fragment is joined at once with the fragments already held that
    /// it touches across a seam and that have its layer and join key; nothing
    /// is emitted until its tile and the tiles it expects complete. A
    /// fragment arriving for a tile already reported complete is held until
    /// resolve(). The polygon, in level-0 coordinates, is copied; the layer is
    /// the merged object's and must be valid. A fragment written to the
    /// scratch file keeps its key: it still joins only fragments of that key.
    /// The fragments of one object must carry one provenance, which the merged
    /// object is emitted with (the list form of ObjectSink::emitTaggedOwned());
    /// an object whose provenance is -1 and whose key is 0 is emitted untagged
    /// (ObjectSink::emitOwned()), as before. Either way the record is handed
    /// over, not copied. With @p admitAtTag the restriction test the run sets
    /// is applied to the tag's anchor rather than the merged object's own, as
    /// the run admits a whole tagged object of a producer admitting at the
    /// tag; the fragments of one object agree on it, as on the provenance.
    /// @param tileIndex The index in the grid of the tile that emitted it.
    /// @param partials One partial per channel, read during this call only;
    /// may be null when @p partialCount is 0.
    /// @param partialCount Number of partials; not negative.
    /// @param joinKey The identity of the region the fragment belongs to, the
    /// same in every tile; any value, 0 by default.
    /// @param provenance The packed anchor of the object the fragment derives
    /// from, or -1 (the default) for none.
    /// @param admitAtTag Whether the merged object is admitted at its tag's
    /// anchor (above); false by default, and read only when @p provenance is
    /// not -1.
    /// @throws InvalidArgumentError When @p tileIndex is outside the grid,
    /// the fragment is empty, the layer is invalid, @p partialCount is
    /// negative, or @p partials is null while @p partialCount is positive;
    /// nothing is recorded.
    /// @throws IoError When the scratch file cannot be created or written,
    /// naming the scratch file; the fragment is recorded but its memory is not
    /// reserved, and the run cannot continue.
    /// @throws InternalError When the memory budget's lock fails, or when the
    /// fragment joins one whose provenance differs, naming the join key; the
    /// fragment is recorded but the run cannot continue.
    /// @throws std::bad_alloc When memory is exhausted.
    /// @par Thread-safety
    /// Safe to call concurrently. Never waits for memory: when the budget is
    /// short, fragments are written to the scratch file instead.
    /// @par Requirements
    /// UR-SEG-3, UR-EXE-2, UR-SEG-11
    void addFragment(int64_t tileIndex, const Polygon&, LayerId, const IntensityPartial* partials,
                     int32_t partialCount, int64_t joinKey = 0, int64_t provenance = -1,
                     bool admitAtTag = false);
    /// As the other form, for a fragment deriving from several objects. The
    /// tags are sorted, duplicates and -1 dropped, and the fragments of one
    /// object must carry the same list. The merged object is emitted with the
    /// list; with no tags and join key 0 it is emitted untagged. The join key
    /// of an untagged object reaches only a sink overriding the list form of
    /// ObjectSink::emitTaggedOwned().
    /// @param tags The packed anchors of the objects the fragment derives
    /// from, in any order, read during this call only; may be null when
    /// @p tagCount is 0.
    /// @param tagCount The number of entries of @p tags; not negative.
    /// @param admitAtTag As for the other form; needs at most one tag.
    /// @throws InvalidArgumentError As the other form, and when @p tagCount is
    /// negative, or @p tags is null while @p tagCount is positive.
    /// @throws InternalError As the other form, and when @p admitAtTag is true
    /// and there are several tags; then nothing is recorded.
    /// @throws IoError As the other form.
    /// @throws std::bad_alloc When memory is exhausted.
    /// @par Thread-safety
    /// Safe to call concurrently. Never waits for memory.
    /// @par Requirements
    /// UR-SEG-3, UR-EXE-2, UR-SEG-11, UR-SEG-18
    void addFragment(int64_t tileIndex, const Polygon&, LayerId, const IntensityPartial* partials,
                     int32_t partialCount, int64_t joinKey, const int64_t* tags, int32_t tagCount, bool admitAtTag);

    /// Reports that a tile is finished. Components all of whose bordering
    /// tiles have completed are merged and emitted to `sink` immediately,
    /// which is what keeps the resident set proportional to the working
    /// frontier rather than to the whole slide.
    ///
    /// Only the objects touching @p tileIndex are re-examined. Report only a
    /// tile that was evaluated: the executor defers a tile skipped by the run's
    /// restriction through an internal path, and a direct caller that reports a
    /// tile it did not evaluate gets objects cut at that tile. Reporting a tile
    /// twice does nothing more.
    /// @param tileIndex The index in the grid of the completed tile.
    /// @param sink Receives the objects that close; ThreadSafe.
    /// @throws InvalidArgumentError When @p tileIndex is outside the grid.
    /// @throws InternalError When a closed object's fragments do not merge
    /// into one polygon; the message names the layer and the fragment and
    /// ring counts, never coordinates.
    /// @throws IoError When a closed object's fragments cannot be read back
    /// from the scratch file, naming it by its role and its path.
    /// @throws ProcessorError Whatever @p sink throws.
    /// @throws std::bad_alloc When memory is exhausted.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3, UR-QA-3
    void notifyTileComplete(int64_t tileIndex, ObjectSink& sink);

    /// Merges and emits whatever remains after the tile pass.
    ///
    /// Every object whose tiles have all completed is emitted. After a pass
    /// that reported every tile, nothing remains; an object some tile of
    /// which was never reported is a broken run and is not emitted. Progress
    /// is reported to the observer, which may be null, under the stage name
    /// "seam merge", one unit per object. The token is checked before each
    /// object. The sink receives the remaining objects and must be ThreadSafe.
    /// @throws InternalError When an object remains whose tiles have not all
    /// completed, naming its layer, or when a remaining object's fragments do
    /// not merge (as notifyTileComplete()).
    /// @throws IoError When a remaining object's fragments cannot be read back
    /// from the scratch file, naming it by its role and its path.
    /// @throws CancelledError When the token is cancelled.
    /// @throws ProcessorError Whatever the sink throws.
    /// @throws std::bad_alloc When memory is exhausted.
    /// @par Thread-safety
    /// Safe to call concurrently, but meant to be called once, after every
    /// addFragment() and notifyTileComplete() call has returned.
    /// @par Requirements
    /// UR-SEG-3
    void resolve(ObjectSink&, ProgressObserver*, const CancellationToken&);

    /// The fragments recorded so far.
    /// @return The count.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t fragmentCount() const noexcept;
    /// The objects merged so far, including those the restriction then
    /// dropped.
    /// @return The count.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t mergedObjectCount() const noexcept;

    /// The fragments currently held in memory, waiting for their objects to
    /// close.
    /// @return The count.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t residentFragmentCount() const noexcept;
    /// The fragments written to the scratch file so far, each counted once.
    /// @return The count.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t spilledFragmentCount() const noexcept;
    /// The bytes written to the scratch file so far: the size of its records.
    /// @return The count.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t spilledBytes() const noexcept;
    /// The most fragments any one object held, closed or still open: what
    /// sets the size of the largest polygon materialised at once.
    /// @return The count; 0 before any fragment.
    /// @throws Nothing.
    /// @par Thread-safety
    /// Safe to call concurrently.
    /// @par Requirements
    /// UR-SEG-3
    int64_t largestComponentFragmentCount() const noexcept;

private:
    friend struct detail::SeamMergerAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
