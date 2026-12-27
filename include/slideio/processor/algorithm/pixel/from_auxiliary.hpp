// Requirements: UR-PIX-12
#pragma once

/**
 * @file from_auxiliary.hpp
 * @brief Bringing a bound raster into the plane chain: `pixel.from_auxiliary`.
 */

#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstdint>

namespace slideio::processor {

/**
 * @brief Creates `pixel.from_auxiliary`: Joint, halo none, every input type,
 * output @p outputType.
 *
 * Replaces the chain's planes with those of the auxiliary raster bound to the
 * run under @p auxiliaryName (Pipeline::auxiliaryRaster()), bit for bit: a
 * stored raster or a rasterised layer then feeds the operations that follow as
 * a scene's channels would. Its own input is ignored; as the chain's first
 * operation it reads no pixel of the scene (Operation::readsSceneInput() is
 * false).
 *
 * With @p plane -1 every plane is copied, in order, and @p planeCount says how
 * many the raster has; with @p plane 0 or more that one plane is copied and
 * @p planeCount must be 1. The output's plane count and type are thus known
 * before the run.
 *
 * The binding is checked against the parameters as each tile is evaluated:
 * apply() throws InvalidArgumentError naming the binding, and so the run fails
 * at its first tile with that error as the cause, when nothing is bound under
 * @p auxiliaryName, when the raster's type is not @p outputType (nothing is
 * converted; follow with `pixel.convert_type`), when @p plane is -1 and the
 * raster does not have exactly @p planeCount planes, or when it has no plane
 * @p plane.
 *
 * Its parameters are `auxiliaryName` and `outputType` (a dataTypeName()
 * spelling), both required by name, `plane` (-1 by default) and `planeCount`
 * (1 by default); Operation::parameters() always holds all four. By name, an
 * unknown key, a value of the wrong type or out of range, or an unknown
 * spelling throws InvalidArgumentError naming the key.
 * @param auxiliaryName The UTF-8 binding name; not null or empty.
 * @param outputType The raster's type; one of the eleven sample types.
 * @param plane The plane to copy, from 0, or -1 for all.
 * @param planeCount The number of planes copied; from 1 to 4096, and 1 when
 * @p plane is 0 or more.
 * @return The operation, never null.
 * @throws InvalidArgumentError When a parameter is outside the values above;
 * the message names the operation and the parameter.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * Safe to call concurrently. The operation's apply() may run concurrently on
 * different contexts.
 * @par Requirements
 * UR-PIX-12
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeFromAuxiliary(const char* auxiliaryName, DataType outputType,
                                                                int32_t plane = -1, int32_t planeCount = 1);

} // namespace slideio::processor
