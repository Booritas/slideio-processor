// Requirements: UR-API-8, UR-API-2, UR-OBS-1, UR-EXE-10
#pragma once

/**
 * @file workspace_summary.hpp
 * @brief describeWorkspace(): writes what a workspace holds as one JSON object.
 */

#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <cstdint>

namespace slideio::processor {

/**
 * @brief Writes what a workspace holds and the state of its stages as one JSON object, for a
 * tool that reads a workspace without linking its types.
 *
 * Reads the workspace only, so it works on a read-only workspace, also while another handle or
 * process runs a stage. The members, in this order:
 * - `summaryVersion`: 1.
 * - `workspacePath`, `isReadOnly`: Workspace::path() and Workspace::isReadOnly().
 * - `slide`: `path`, `sceneIndex`, `sceneOpen` and, only when `sceneOpen` is true, `width` and
 *   `height` (level-0 pixels), `channels` and `levels`. `sceneOpen` is false when the slide file
 *   is no longer there or SlideIO cannot describe the scene; that is never an error here.
 * - `pixelSize`: `um`, micrometres per level-0 pixel, 0 when unknown, and `overridden`.
 * - `provenance`: `slideId`, `libraryVersion` and `created` (milliseconds since the Unix epoch).
 * - `layers`, in id order, the pixel layer first: `name`; `kind`, "Pixel" for the pixel layer,
 *   else "Semantic" or "Primitive"; `parent`, a layer name, null for the pixel layer and a
 *   primitive one; `isDropped`; `objectCount`, the objects of Complete stages only;
 *   `droppedObjectCount`; `writerStages`, the names of the stages declared to write it
 *   (for a stage whose record cannot be read, the layers the store holds for it);
 *   `analysisLevel`, the coarsest pyramid level it was written at, null for the pixel layer and
 *   a layer nothing was written to; `declaredMeasurementKinds`, the MeasurementKind spellings in
 *   the `measurements` parameters of its writer stages, their union in enumeration order, an
 *   operation's default standing for a parameter left out (a stage that writes several layers
 *   counts for each); `assertedMeasurementNames`, the measurement names asserted by the stages
 *   that declare to annotate the layer, in ascending byte order (a stage that annotates several
 *   layers counts for each).
 * - `rasters`, in id order: `name`, `type` (dataTypeName()), `planes`, `compression` ("None",
 *   "Lzw" or "Deflate"), `isPopulated`, and `writerStage`, the stage that populated it, null
 *   while it is not populated.
 * - `stages`, in id order: `name`; `status`, the StageStatus enumerator; `isStale`;
 *   `staleSinceUnixMs`, 0 when not stale or not known; `dependencies`, each `stage` and
 *   `explicit`; `isRunnable`; `runBlocker`, null when runnable, else `reason`, the RunBlocker
 *   enumerator, and `stage`, the name it concerns or null; `outcome`, "" when none is recorded;
 *   `counters`, the stored object, or null when none is recorded; `record`, the stored stage
 *   record.
 * - `vocabulary`, in id order: `name` and `origin`, the LabelOrigin enumerator.
 * - `measurementNames`: every measurement name the store holds, in ascending byte order.
 *
 * `counters` and `record` are embedded as JSON; a stored text that does not parse is written as
 * a JSON string instead.
 *
 * The parts are read one after another, not in one snapshot: a summary taken while a stage runs
 * can combine states from before and after a commit. For the same reason the text may grow
 * between a call that queries the length and one that fills a buffer: a returned length not
 * below `capacity` means the text was truncated and the caller should ask again.
 * @param workspace An open workspace.
 * @param buffer Receives the text and a terminator; null queries the length.
 * @param capacity The buffer capacity in bytes, terminator included. A shorter buffer receives
 * a truncated, terminated text.
 * @return The text length in bytes excluding the terminator.
 * @throws IoError When the workspace is closed, or when SQLite fails.
 * @throws InvalidArgumentError When a stage is declared again with fewer dependencies while the
 * summary reads them.
 * @throws InternalError When a stored geometry is corrupt, or serialisation fails.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Reads the workspace through its ThreadSafe accessors, so other threads may read or run it
 * meanwhile. The asserted measurement names go through
 * AnnotationStore::assertedMeasurementColumnCount(), whose snapshot belongs to the store: no
 * other thread may use that pair of calls, export a CSV, or describe the same Workspace object
 * at the same time.
 * @par Requirements
 * UR-API-8, UR-API-2, UR-OBS-1, UR-EXE-10
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS int32_t describeWorkspace(Workspace& workspace, char* buffer, int32_t capacity);

} // namespace slideio::processor
