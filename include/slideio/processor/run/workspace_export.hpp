// Requirements: UR-API-2, UR-RES-7, UR-RES-8, UR-RES-9, UR-RES-11
#pragma once

/**
 * @file workspace_export.hpp
 * @brief writeExport(): writes one export of an open workspace to a file.
 */

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/reporting/export_result.hpp>
#include <slideio/processor/run/export_spec.hpp>
#include <slideio/processor/workspace/workspace.hpp>

namespace slideio::processor {

/**
 * @brief Writes one export of `workspace` to `path`, as step 5 of SlideRun does: through the
 * export's writer, which writes "<path>.partial" and renames it onto `path` only when
 * complete (CsvWriter, GeoJsonExporter, rasteriseLabels() with MaskWriter, or
 * RasterTiffWriter, by ExportSpec::kind(); see SlideRun for what each writes).
 *
 * Reads the workspace only, so it works on a read-only workspace. The mask and raster
 * carry the workspace's pixel size (the stored override, read from the store when the
 * export runs, else the slide's own x resolution) when there is one. The CSV and GeoJSON
 * carry the micrometre values the stage's last run stored, so an export of a stage marked
 * stale by a pixel-size change, before it re-runs, has a TIFF tag of the new pixel size
 * beside CSV and GeoJSON values computed with the old one: exports do not check staleness.
 * SlideRun re-runs stale stages before it exports. The CSV and GeoJSON provenance carries
 * `slideId` in place of the slide path.
 * @param workspace An open workspace.
 * @param spec The export; its file name is not used, `path` is.
 * @param path UTF-8 path of the file to write, the full path. Its parent directory must
 * exist: the function makes no directory.
 * @param slideId Written in place of the slide path in CSV and GeoJSON provenance; null is "".
 * @param observer Progress observer, or null.
 * @param token Cancellation token.
 * @return The writer's result. When cancelled, wasCancelled() is true and no file is left
 * ("<path>.partial" included); the caller decides what to raise.
 * @throws InvalidArgumentError With a message starting "writeExport: " when `path` is null
 * or empty; when the layer of an object export is not in the workspace, or the raster of a
 * raster export is not in it or no stage has written it (the message names it).
 * @throws InternalError When SlideIO fails to describe the scene, or a raster was written at
 * a level the scene does not have.
 * @throws IoError As the export writers.
 * @par Thread-safety
 * Reads the workspace through its ThreadSafe accessors only, so other threads may read
 * the workspace (its accessors, store queries and cursors) meanwhile. One writeExport()
 * per workspace at a time, and none while the workspace executes a stage (single-writer
 * for execution, Assumption 6).
 * @par Requirements
 * UR-API-2, UR-RES-7, UR-RES-8, UR-RES-9, UR-RES-11
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS ExportResult writeExport(Workspace& workspace, const ExportSpec& spec,
                                                          const char* path, const char* slideId,
                                                          ProgressObserver* observer,
                                                          const CancellationToken& token);

} // namespace slideio::processor
