#pragma once

/**
 * @file reporting.hpp
 * @brief Umbrella header: includes every public header of the reporting module.
 *
 * Including this file is equivalent to including each header under
 * slideio/processor/reporting/ individually. It currently covers column_schema.hpp,
 * csv_writer.hpp, export_result.hpp, geojson_exporter.hpp, label_mask.hpp, materialise.hpp, raster_tiff_writer.hpp
 * and scores.hpp.
 *
 * Thread-safety: not applicable (declarations only).
 */

#include <slideio/processor/reporting/column_schema.hpp>
#include <slideio/processor/reporting/csv_writer.hpp>
#include <slideio/processor/reporting/export_result.hpp>
#include <slideio/processor/reporting/geojson_exporter.hpp>
#include <slideio/processor/reporting/label_mask.hpp>
#include <slideio/processor/reporting/materialise.hpp>
#include <slideio/processor/reporting/raster_tiff_writer.hpp>
#include <slideio/processor/reporting/scores.hpp>
