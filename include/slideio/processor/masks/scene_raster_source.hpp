// Requirements: UR-RES-21
#pragma once

/**
 * @file scene_raster_source.hpp
 * @brief makeSceneRasterSource(): a TileRasterSource reading one channel of a SlideIO scene,
 * the inverse of label_scene.hpp.
 */

#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/export.hpp>

#include <cstdint>
#include <memory>

namespace slideio {
class Scene;
} // namespace slideio

namespace slideio::processor {

/**
 * @brief Presents one channel of a scene as a one-plane raster source, whose plane type is
 * the channel's.
 *
 * The scene covers the slide from its top left corner: pixel (0, 0) of its level 0 is at
 * slide (0, 0), and its level 0 pixels are the slide's level-0 pixels. Its pyramid level k
 * therefore has the scale width(0) / width(k). The three-argument form places a scene
 * whose level 0 is coarser than the slide's.
 *
 * fillTile() reads the pixels of the scene level whose scale is the view's: the level whose
 * pixel edges, mapped with llround(edge * scale) as the framework maps a level, give the
 * view's slideRect exactly. Nothing is resampled, and BlockView::level() is not consulted,
 * since it numbers the slide's levels, not the scene's. Pixels of the view outside the
 * level (a tile grown by a halo) read 0; only z slice 0 and time frame 0 are read.
 *
 * fillTile() throws InvalidArgumentError, leaving the view untouched, when the view is null,
 * does not hold exactly one plane of the source's type, has no derivable scale, matches no
 * level of the scene, or has no pixel inside that level. It throws IoError, with SlideIO's
 * text as the cause, when the read fails.
 * @param scene The scene; not null. Shared for the source's life.
 * @param channel The channel, from 0 to the scene's channel count - 1.
 * @return The source.
 * @throws InvalidArgumentError When the scene is null, the channel is out of range, or a level
 * of the scene has no pixels.
 * @throws UnsupportedDataTypeError When the channel's type has no DataType.
 * @throws IoError When SlideIO fails to describe the scene.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * The returned source is ThreadSafe, as the scene's block reads are.
 * @par Requirements
 * UR-RES-21
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS TileRasterSourcePtr makeSceneRasterSource(std::shared_ptr<slideio::Scene> scene,
                                                                          int32_t channel);

/**
 * @brief As the two-argument form, for a scene whose level 0 is coarser than the slide's: an
 * image sized at a pyramid level of the slide, such as a label mask made at level 2.
 *
 * Level-0 pixels of the scene are `level0Scale` slide level-0 pixels on each side, so its
 * pyramid level k has the scale level0Scale * width(0) / width(k).
 * @param scene The scene; not null. Shared for the source's life.
 * @param channel The channel, from 0 to the scene's channel count - 1.
 * @param level0Scale Slide level-0 pixels per pixel of the scene's level 0; finite and at
 * least 1. For an image sized at a pyramid level of the slide, that level's scale
 * (slide width / level width).
 * @return The source.
 * @throws InvalidArgumentError As the two-argument form, and when the scale is not finite or
 * is below 1.
 * @throws UnsupportedDataTypeError As the two-argument form.
 * @throws IoError As the two-argument form.
 * @throws std::bad_alloc When memory is exhausted.
 * @par Thread-safety
 * The returned source is ThreadSafe.
 * @par Requirements
 * UR-RES-21
 */
SLIDEIO_PROCESSOR_ENGINE_EXPORTS TileRasterSourcePtr makeSceneRasterSource(std::shared_ptr<slideio::Scene> scene,
                                                                          int32_t channel, double level0Scale);

} // namespace slideio::processor
