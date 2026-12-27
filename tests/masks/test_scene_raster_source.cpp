// Requirements: UR-RES-21
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/masks/masks.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace slideio::processor {
namespace {

using testing_support::TempDirectory;

// A slide file opened through SlideIO, kept with its directory.
struct OpenedScene {
    TempDirectory dir;
    std::shared_ptr<slideio::Slide> slide;
    std::shared_ptr<slideio::Scene> scene;

    OpenedScene() { std::filesystem::create_directories(dir.path()); }

    void open(const std::filesystem::path& file) {
        slide = slideio::openSlide(file.u8string(), "");
        scene = slide->getScene(0);
    }
};

// One plane of `type`, initialised to 0xAB so that an unwritten pixel shows.
struct Plane {
    Plane(int64_t width, int64_t height, DataType type = DataType::Byte)
        : width(width), height(height), type(type),
          data(static_cast<size_t>(width * height * dataTypeSizeBytes(type)), 0xAB) {}

    BlockView view(const Rect64& slideRect, int32_t level = 0) {
        BlockPlane plane{data.data(), type, width * dataTypeSizeBytes(type), 0};
        return BlockView(width, height, slideRect, level, &plane, 1);
    }

    uint8_t at(int64_t x, int64_t y) const { return data[static_cast<size_t>(y * width + x)]; }

    int64_t width;
    int64_t height;
    DataType type;
    std::vector<uint8_t> data;
};

TEST(SceneRasterSource, FillsATileFromAChannel) {
    OpenedScene s;
    s.open(testing_support::writeTestSlide(s.dir.path() / "slide.tif", 200, 100));

    TileRasterSourcePtr source = makeSceneRasterSource(s.scene, 1);
    ASSERT_NE(source, nullptr);
    EXPECT_EQ(source->planeType(), DataType::Byte);
    EXPECT_EQ(source->planeCount(), 1);

    // Channel 1 of the test slide is y & 0xFF.
    Plane tile(50, 30);
    BlockView view = tile.view(Rect64{70, 40, 50, 30});
    source->fillTile(view);
    for (int64_t y = 0; y < 30; ++y) {
        for (int64_t x = 0; x < 50; ++x) ASSERT_EQ(tile.at(x, y), 40 + y) << x << "," << y;
    }

    // A tile grown by a halo over the scene's edge reads 0 outside, as a stored raster does.
    // Channel 0 is x & 0xFF.
    Plane edge(8, 8);
    BlockView edgeView = edge.view(Rect64{-4, 96, 8, 8});
    makeSceneRasterSource(s.scene, 0)->fillTile(edgeView);
    for (int64_t y = 0; y < 8; ++y) {
        for (int64_t x = 0; x < 8; ++x) {
            const int expected = x >= 4 && y < 4 ? static_cast<int>(x - 4) : 0;
            ASSERT_EQ(edge.at(x, y), expected) << x << "," << y;
        }
    }
}

TEST(SceneRasterSource, RefusesAViewOfAnotherTypeOrPlaneCount) {
    OpenedScene s;
    s.open(testing_support::writeTestSlide(s.dir.path() / "slide.tif", 200, 100));
    TileRasterSourcePtr source = makeSceneRasterSource(s.scene, 0);

    BlockView null;
    EXPECT_THROW(source->fillTile(null), InvalidArgumentError);

    Plane wide(16, 16, DataType::UInt16);
    BlockView wrongType = wide.view(Rect64{0, 0, 16, 16});
    EXPECT_THROW(source->fillTile(wrongType), InvalidArgumentError);

    std::vector<uint8_t> first(256, 0xAB);
    std::vector<uint8_t> second(256, 0xAB);
    const BlockPlane planes[] = {{first.data(), DataType::Byte, 16, 0}, {second.data(), DataType::Byte, 16, 1}};
    BlockView twoPlanes(16, 16, Rect64{0, 0, 16, 16}, 0, planes, 2);
    EXPECT_THROW(source->fillTile(twoPlanes), InvalidArgumentError);

    // A scale no level of the scene has.
    Plane scaled(16, 16);
    BlockView unmatched = scaled.view(Rect64{0, 0, 32, 32});
    EXPECT_THROW(source->fillTile(unmatched), InvalidArgumentError);

    // A rect with no pixel of the level.
    Plane beyond(16, 16);
    BlockView outside = beyond.view(Rect64{200, 0, 16, 16});
    EXPECT_THROW(source->fillTile(outside), InvalidArgumentError);

    // A refused view is not written.
    EXPECT_EQ(scaled.data, std::vector<uint8_t>(256, 0xAB));
    EXPECT_EQ(beyond.data, std::vector<uint8_t>(256, 0xAB));

    EXPECT_THROW(makeSceneRasterSource(nullptr, 0), InvalidArgumentError);
    EXPECT_THROW(makeSceneRasterSource(s.scene, -1), InvalidArgumentError);
    EXPECT_THROW(makeSceneRasterSource(s.scene, 3), InvalidArgumentError);
    EXPECT_THROW(makeSceneRasterSource(s.scene, 0, 0.5), InvalidArgumentError);
}

TEST(SceneRasterSource, FillsAtALowerLevel) {
    OpenedScene s;
    // Nine discs of radius 20; the first is centred at (85, 85). Level 1 pixel (x, y) is
    // level-0 pixel (2x, 2y).
    s.open(testing_support::writeBlobSlide(s.dir.path() / "slide.svs", 512, 512, 2));
    ASSERT_EQ(s.scene->getNumZoomLevels(), 2);

    const auto expectDisc = [](const Plane& tile, int64_t originX, int64_t originY) {
        int inside = 0;
        for (int64_t y = 0; y < tile.height; ++y) {
            for (int64_t x = 0; x < tile.width; ++x) {
                const int64_t dx = 2 * (originX + x) - 85;
                const int64_t dy = 2 * (originY + y) - 85;
                const bool disc = dx * dx + dy * dy <= 20 * 20;
                inside += disc ? 1 : 0;
                ASSERT_EQ(tile.at(x, y), disc ? 20 : 255) << x << "," << y;
            }
        }
        EXPECT_GT(inside, 0);
        EXPECT_LT(inside, tile.width * tile.height);
    };

    Plane tile(32, 24);
    BlockView view = tile.view(Rect64{50, 60, 64, 48}, 1);
    makeSceneRasterSource(s.scene, 0)->fillTile(view);
    expectDisc(tile, 25, 30);

    // The level-1 page as an image of its own, its pixels 2 slide pixels each: what a mask
    // sized at a pyramid level of the slide is.
    OpenedScene level1;
    level1.open(testing_support::writeTestSlide(level1.dir.path() / "mask.tif", 101, 51));
    Plane mapped(20, 10);
    // 201 / 101 is not an integer: the framework's llround edges must still be matched.
    const double scale = 201.0 / 101.0;
    BlockView mappedView = mapped.view(Rect64{60, 20, 40, 20}, 1);
    makeSceneRasterSource(level1.scene, 0, scale)->fillTile(mappedView);
    for (int64_t y = 0; y < 10; ++y) {
        for (int64_t x = 0; x < 20; ++x) ASSERT_EQ(mapped.at(x, y), 30 + x) << x << "," << y;
    }
}

} // namespace
} // namespace slideio::processor
