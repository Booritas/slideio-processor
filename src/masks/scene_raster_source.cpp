// Requirements: UR-RES-21
#include <slideio/processor/masks/scene_raster_source.hpp>
#include "core/detail/diagnostics.hpp"
#include "core/detail/level_mapping.hpp"

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>

#include <slideio/core/levelinfo.hpp>
#include <slideio/slideio/scene.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kFillTile = "TileRasterSource::fillTile";

[[noreturn]] void invalid(const std::string& message) { throw InvalidArgumentError(message.c_str()); }

// Called from a catch block: a SlideIO failure becomes IoError, naming the slide and keeping
// SlideIO's text as the cause.
[[noreturn]] void rethrowAsIoError(const char* what, const std::string& path) {
    try {
        throw;
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        ErrorContext context;
        const std::string causeText = detail::diagnosticText(e);
        context.cause = causeText.c_str();
        const std::string message = path.empty() ? std::string(what) : detail::withPath(what, path);
        throw IoError(message.c_str(), context);
    }
}

struct LevelSize {
    int64_t width;
    int64_t height;
};

// The first pixel of the level whose edges, mapped to the slide at `scale`, are exactly
// [start, start + extent) for `count` pixels. False when the level's grid has no such edges.
bool levelOrigin(int64_t start, int64_t extent, int64_t count, double scale, int64_t& origin) noexcept {
    return detail::levelOrdinateAtOrBelow(start, scale, origin) && detail::levelToLevel0(origin, scale) == start &&
           detail::levelToLevel0(origin + count, scale) == start + extent;
}

class SceneRasterSource final : public TileRasterSource {
public:
    SceneRasterSource(std::shared_ptr<slideio::Scene> scene, int32_t channel, double level0Scale)
        : scene_(std::move(scene)), channel_(channel), level0Scale_(level0Scale) {
        if (!scene_) invalid("makeSceneRasterSource: the scene is null");
        if (!std::isfinite(level0Scale_) || level0Scale_ < 1.0) {
            invalid("makeSceneRasterSource: the scale " + std::to_string(level0Scale_) + " is not finite and at least 1");
        }
        try {
            path_ = scene_->getFilePath();
            const int channels = scene_->getNumChannels();
            if (channel_ < 0 || channel_ >= channels) {
                invalid("makeSceneRasterSource: channel " + std::to_string(channel_) + " is out of range; the scene has " +
                        std::to_string(channels));
            }
            type_ = dataTypeFromSlideio(static_cast<int32_t>(scene_->getChannelDataType(channel_)));
            const int reported = scene_->getNumZoomLevels();
            for (int level = 0; level < reported; ++level) {
                const slideio::LevelInfo* info = scene_->getLevelInfo(level);
                if (info == nullptr) throw IoError("makeSceneRasterSource: SlideIO reported no such level");
                levels_.push_back(LevelSize{info->getSize().width, info->getSize().height});
            }
            if (reported <= 0) {
                const std::tuple<int, int, int, int> rect = scene_->getRect();
                levels_.push_back(LevelSize{std::get<2>(rect), std::get<3>(rect)});
            }
        } catch (...) {
            rethrowAsIoError("makeSceneRasterSource: SlideIO failed to describe the scene", path_);
        }
        if (type_ == DataType::Unknown) {
            throw UnsupportedDataTypeError("makeSceneRasterSource: the channel has a sample type the pipeline does not support",
                                           DataType::Unknown, DataTypeSet::all());
        }
        for (const LevelSize& level : levels_) {
            if (level.width <= 0 || level.height <= 0) invalid("makeSceneRasterSource: a level of the scene has no pixels");
        }
    }

    void fillTile(BlockView& out) override {
        validateView(out);
        const Rect64 rect = out.slideRect();
        const int64_t width = out.width();
        const int64_t height = out.height();

        // The level whose pixel grid gives the view's rect; of two that do (a view a few
        // pixels wide), the one whose scale is nearer the view's.
        const double viewScale = static_cast<double>(rect.width) / static_cast<double>(width);
        int level = -1;
        double nearest = 0.0;
        int64_t originX = 0;
        int64_t originY = 0;
        for (size_t k = 0; k < levels_.size(); ++k) {
            const double scale = level0Scale_ * (static_cast<double>(levels_.front().width) /
                                                 static_cast<double>(levels_[k].width));
            int64_t x = 0;
            int64_t y = 0;
            if (!levelOrigin(rect.x, rect.width, width, scale, x) || !levelOrigin(rect.y, rect.height, height, scale, y)) {
                continue;
            }
            const double distance = std::abs(scale - viewScale);
            if (level < 0 || distance < nearest) {
                level = static_cast<int>(k);
                nearest = distance;
                originX = x;
                originY = y;
            }
        }
        const std::string view = "the view of " + std::to_string(width) + " x " + std::to_string(height) +
                                 " pixels over slide rect (" + std::to_string(rect.x) + ", " + std::to_string(rect.y) +
                                 ", " + std::to_string(rect.width) + ", " + std::to_string(rect.height) + ")";
        if (level < 0) invalid(std::string(kFillTile) + ": no level of the scene matches the scale of " + view);

        const LevelSize& size = levels_[static_cast<size_t>(level)];
        const int64_t x0 = std::max<int64_t>(originX, 0);
        const int64_t y0 = std::max<int64_t>(originY, 0);
        const int64_t x1 = std::min<int64_t>(originX + width, size.width);
        const int64_t y1 = std::min<int64_t>(originY + height, size.height);
        if (x1 <= x0 || y1 <= y0) {
            invalid(std::string(kFillTile) + ": " + view + " has no pixel inside level " + std::to_string(level) +
                    " of the scene, which is " + std::to_string(size.width) + " x " + std::to_string(size.height));
        }

        // The part inside the level is read before the view is written, so a failed read
        // leaves the view untouched.
        const int64_t w = x1 - x0;
        const int64_t h = y1 - y0;
        const auto sample = static_cast<size_t>(dataTypeSizeBytes(type_));
        const size_t rowBytes = static_cast<size_t>(w) * sample;
        std::vector<uint8_t> buffer(rowBytes * static_cast<size_t>(h));
        try {
            const auto blockWidth = static_cast<int>(w);
            const auto blockHeight = static_cast<int>(h);
            scene_->readResampledLevelBlockChannels(
                level, std::make_tuple(static_cast<int>(x0), static_cast<int>(y0), blockWidth, blockHeight),
                std::make_tuple(blockWidth, blockHeight), std::vector<int>{channel_}, buffer.data(), buffer.size());
        } catch (...) {
            rethrowAsIoError("TileRasterSource::fillTile: SlideIO failed to read the block", path_);
        }

        auto* base = static_cast<uint8_t*>(out.planeData(0));
        const int64_t stride = out.planeRowStrideBytes(0);
        for (int64_t y = 0; y < height; ++y) std::memset(base + y * stride, 0, static_cast<size_t>(width) * sample);
        uint8_t* target = base + (y0 - originY) * stride + (x0 - originX) * static_cast<int64_t>(sample);
        for (int64_t y = 0; y < h; ++y) {
            std::memcpy(target + y * stride, buffer.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
        }
    }

    DataType planeType() const override { return type_; }

    int32_t planeCount() const override { return 1; }

private:
    // The stored source's checks (ruling S50), for its one plane.
    void validateView(const BlockView& out) const {
        const std::string at = std::string(kFillTile) + ": ";
        if (out.isNull()) invalid(at + "the view is null");
        if (out.planeCount() != 1) {
            invalid(at + "the view has " + std::to_string(out.planeCount()) + " planes; the raster has 1");
        }
        if (out.planeType(0) != type_) {
            invalid(at + "plane 0 of the view is " + dataTypeName(out.planeType(0)) + "; the raster's planes are " +
                    dataTypeName(type_));
        }
        const Rect64 rect = out.slideRect();
        if (out.width() <= 0 || out.height() <= 0 || rect.width <= 0 || rect.height <= 0) {
            invalid(at + "the view has no derivable scale: it is " + std::to_string(out.width()) + " x " +
                    std::to_string(out.height()) + " pixels over " + std::to_string(rect.width) + " x " +
                    std::to_string(rect.height) + " level-0 pixels");
        }
    }

    std::shared_ptr<slideio::Scene> scene_;
    int32_t channel_;
    double level0Scale_;
    std::string path_;  // "" when the scene reports no file
    DataType type_ = DataType::Unknown;
    std::vector<LevelSize> levels_;
};

} // namespace

TileRasterSourcePtr makeSceneRasterSource(std::shared_ptr<slideio::Scene> scene, int32_t channel) {
    return makeSceneRasterSource(std::move(scene), channel, 1.0);
}

TileRasterSourcePtr makeSceneRasterSource(std::shared_ptr<slideio::Scene> scene, int32_t channel,
                                          double level0Scale) {
    return std::make_shared<SceneRasterSource>(std::move(scene), channel, level0Scale);
}

} // namespace slideio::processor
