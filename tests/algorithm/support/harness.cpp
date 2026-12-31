// Requirements: UR-ALG-6, UR-IMG-10, UR-IMG-11, UR-QA-2, UR-SEG-11
#include <algorithm/support/harness.hpp>

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/slideio/scene.hpp>

#include <algorithm/detail/sample_codec.hpp>
#include <pipeline/detail/fragment_merge.hpp>
#include <pipeline/detail/operation_context_state.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace slideio::processor::testing_support {

namespace {

template <typename T>
void put(uint8_t* at, double v) {
    T sample;
    if constexpr (std::is_integral<T>::value) {
        if (std::isnan(v)) {
            sample = 0;
        } else if (v <= static_cast<double>(std::numeric_limits<T>::lowest())) {
            sample = std::numeric_limits<T>::lowest();
        } else if (v >= static_cast<double>(std::numeric_limits<T>::max())) {
            sample = std::numeric_limits<T>::max();
        } else {
            sample = static_cast<T>(v);
        }
    } else {
        sample = static_cast<T>(v);
    }
    std::memcpy(at, &sample, sizeof sample);
}

void encode(DataType type, uint8_t* at, double v) {
    switch (type) {
    case DataType::Byte: put<uint8_t>(at, v); break;
    case DataType::Int8: put<int8_t>(at, v); break;
    case DataType::UInt16: put<uint16_t>(at, v); break;
    case DataType::Int16: put<int16_t>(at, v); break;
    case DataType::UInt32: put<uint32_t>(at, v); break;
    case DataType::Int32: put<int32_t>(at, v); break;
    case DataType::UInt64: put<uint64_t>(at, v); break;
    case DataType::Int64: put<int64_t>(at, v); break;
    case DataType::Float32: put<float>(at, v); break;
    case DataType::Float64: put<double>(at, v); break;
    default: throw std::invalid_argument("applyDirect: use applyDirectRaw for this type");
    }
}

BlockView viewOf(int64_t width, int64_t height, std::vector<std::vector<uint8_t>>& planes,
                 const std::vector<DataType>& types, const std::vector<int32_t>& channels, size_t first,
                 size_t count) {
    std::vector<BlockPlane> described;
    for (size_t p = first; p < first + count; ++p) {
        described.push_back(BlockPlane{planes[p].data(), types[p], width * dataTypeSizeBytes(types[p]),
                                       channels[p]});
    }
    return BlockView(width, height, Rect64{0, 0, width, height}, 0, described.data(),
                     static_cast<int32_t>(described.size()));
}

using Around = std::function<void(const ApplyCall& apply)>;

// Where an object-producing operation's output goes in a direct application.
struct ObjectPlumbing {
    ObjectSink* sink = nullptr;
    detail::SeamFragmentCallback fragments;
};

void applyOnce(Operation& op, const BlockView& input, BlockView& output, int64_t width, int64_t height,
               const Halo& halo, const Around& around, double pixelSizeMicrons, const ObjectPlumbing* objects) {
    detail::OperationContextState state;
    state.input = &input;
    state.output = &output;
    if (objects != nullptr) {
        state.objectSink = objects->sink;
        state.targetLayer = objectsLayer();
        state.seamFragment = objects->fragments;
    }
    state.level = 0;
    state.tileRectAtLevel = state.tileRect = Rect64{0, 0, width, height};
    state.haloRectAtLevel = state.haloRect =
        Rect64{-halo.left, -halo.top, width + halo.left + halo.right, height + halo.top + halo.bottom};
    state.levelScale = 1.0;
    state.pixelSizeMicrons = pixelSizeMicrons;
    state.tileIndex = 0;
    // The context is complete before the call is made, so a caller measuring
    // the call sees apply() alone.
    const auto context = detail::OperationContextAccess::make(std::move(state));
    const ApplyCall call = [&op, &context] { op.apply(*context); };
    around(call);
}

std::vector<std::vector<uint8_t>> encodePlanes(const std::vector<DataType>& inputTypes, int64_t width,
                                               int64_t height,
                                               const std::function<double(int32_t, int64_t, int64_t)>& pixel) {
    std::vector<std::vector<uint8_t>> raw;
    for (size_t p = 0; p < inputTypes.size(); ++p) {
        const int32_t size = dataTypeSizeBytes(inputTypes[p]);
        std::vector<uint8_t> bytes(static_cast<size_t>(width * height * size), 0);
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                encode(inputTypes[p], &bytes[static_cast<size_t>((y * width + x) * size)],
                       pixel(static_cast<int32_t>(p), x, y));
            }
        }
        raw.push_back(std::move(bytes));
    }
    return raw;
}

Image applyRaw(Operation& op, const std::vector<DataType>& inputTypes, const std::vector<int32_t>& sourceChannels,
               int64_t width, int64_t height, const std::vector<std::vector<uint8_t>>& rawPlanes,
               const Around& around, double pixelSizeMicrons, const ObjectPlumbing* objects = nullptr);

} // namespace

double Image::at(int32_t plane, int64_t x, int64_t y) const {
    const DataType type = types.at(static_cast<size_t>(plane));
    const uint8_t* row = planes.at(static_cast<size_t>(plane)).data() + y * width * dataTypeSizeBytes(type);
    const detail::Sample s = detail::readSample(row, x, type);
    switch (s.kind) {
    case detail::Sample::Kind::Signed: return static_cast<double>(s.s);
    case detail::Sample::Kind::Unsigned: return static_cast<double>(s.u);
    case detail::Sample::Kind::Float: return s.f;
    }
    return 0.0;
}

Image applyDirect(Operation& op, const std::vector<DataType>& inputTypes,
                  const std::vector<int32_t>& sourceChannels, int64_t width, int64_t height,
                  const std::function<double(int32_t plane, int64_t x, int64_t y)>& pixel,
                  double pixelSizeMicrons) {
    return applyDirectRaw(op, inputTypes, sourceChannels, width, height,
                          encodePlanes(inputTypes, width, height, pixel),
                          pixelSizeMicrons);
}

Image applyDirectAround(Operation& op, const std::vector<DataType>& inputTypes,
                        const std::vector<int32_t>& sourceChannels, int64_t width, int64_t height,
                        const std::function<double(int32_t plane, int64_t x, int64_t y)>& pixel,
                        const std::function<void(const ApplyCall& apply)>& around,
                        double pixelSizeMicrons) {
    return applyRaw(op, inputTypes, sourceChannels, width, height, encodePlanes(inputTypes, width, height, pixel),
                    around, pixelSizeMicrons);
}

Image applyDirectRaw(Operation& op, const std::vector<DataType>& inputTypes,
                     const std::vector<int32_t>& sourceChannels, int64_t width, int64_t height,
                     const std::vector<std::vector<uint8_t>>& rawPlanes, double pixelSizeMicrons) {
    return applyRaw(op, inputTypes, sourceChannels, width, height, rawPlanes,
                    [](const ApplyCall& apply) { apply(); }, pixelSizeMicrons);
}

namespace {

Image applyRaw(Operation& op, const std::vector<DataType>& inputTypes, const std::vector<int32_t>& sourceChannels,
               int64_t width, int64_t height, const std::vector<std::vector<uint8_t>>& rawPlanes,
               const Around& around, double pixelSizeMicrons, const ObjectPlumbing* objects) {
    if (inputTypes.empty() || inputTypes.size() != sourceChannels.size() || inputTypes.size() != rawPlanes.size()) {
        throw std::invalid_argument("applyDirectRaw: one type, channel and plane per input plane");
    }
    for (size_t p = 0; p < rawPlanes.size(); ++p) {
        if (rawPlanes[p].size() != static_cast<size_t>(width * height * dataTypeSizeBytes(inputTypes[p]))) {
            throw std::invalid_argument("applyDirectRaw: a plane has the wrong byte count");
        }
    }
    // The input covers the tile grown by the halo; the border reads as zero.
    const Halo halo = op.halo();
    const int64_t inWidth = width + halo.left + halo.right;
    const int64_t inHeight = height + halo.top + halo.bottom;
    std::vector<std::vector<uint8_t>> in;
    for (size_t p = 0; p < rawPlanes.size(); ++p) {
        const int64_t size = dataTypeSizeBytes(inputTypes[p]);
        std::vector<uint8_t> padded(static_cast<size_t>(inWidth * inHeight * size), uint8_t{0});
        for (int64_t y = 0; y < height; ++y) {
            std::memcpy(&padded[static_cast<size_t>(((y + halo.top) * inWidth + halo.left) * size)],
                        &rawPlanes[p][static_cast<size_t>(y * width * size)], static_cast<size_t>(width * size));
        }
        in.push_back(std::move(padded));
    }

    Image out;
    out.width = width;
    out.height = height;
    std::vector<int32_t> outChannels;
    if (op.arity() == ChannelArity::Joint) {
        const int32_t count = op.outputPlaneCount(static_cast<int32_t>(inputTypes.size()));
        for (int32_t j = 0; j < count; ++j) {
            out.types.push_back(op.outputType(inputTypes.front()));
            outChannels.push_back(sourceChannels[std::min(static_cast<size_t>(j), sourceChannels.size() - 1)]);
        }
    } else {
        for (size_t p = 0; p < inputTypes.size(); ++p) {
            out.types.push_back(op.outputType(inputTypes[p]));
            outChannels.push_back(sourceChannels[p]);
        }
    }
    for (DataType type : out.types) {
        out.planes.emplace_back(static_cast<size_t>(width * height * dataTypeSizeBytes(type)), uint8_t{0});
    }

    if (op.arity() == ChannelArity::Joint) {
        const BlockView input = viewOf(inWidth, inHeight, in, inputTypes, sourceChannels, 0, in.size());
        BlockView output = viewOf(width, height, out.planes, out.types, outChannels, 0, out.planes.size());
        applyOnce(op, input, output, width, height, halo, around, pixelSizeMicrons, objects);
    } else {
        for (size_t p = 0; p < in.size(); ++p) {
            const BlockView input = viewOf(inWidth, inHeight, in, inputTypes, sourceChannels, p, 1);
            BlockView output = viewOf(width, height, out.planes, out.types, outChannels, p, 1);
            applyOnce(op, input, output, width, height, halo, around, pixelSizeMicrons, objects);
        }
    }
    return out;
}

// Assembles the analysis level from the tiles, mapping each tile's level-0 rect
// to level pixels by the scene-to-level width ratio.
class AssemblingRasterSink : public RasterSink {
public:
    AssemblingRasterSink(int64_t width, int64_t height, double downsample)
        : width_(width), height_(height), downsample_(downsample) {}

    void writeTile(const BlockView& tile) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (types_.empty()) {
            for (int32_t p = 0; p < tile.planeCount(); ++p) {
                types_.push_back(tile.planeType(p));
                planes_.emplace_back(static_cast<size_t>(width_ * height_ * dataTypeSizeBytes(tile.planeType(p))),
                                     uint8_t{0});
            }
        }
        const Rect64 r = tile.slideRect();
        const int64_t x0 = std::llround(static_cast<double>(r.x) / downsample_);
        const int64_t y0 = std::llround(static_cast<double>(r.y) / downsample_);
        // Only the part of the tile inside the level is kept; a tile at or past
        // its edge contributes nothing.
        const int64_t skipX = std::max<int64_t>(0, -x0);
        const int64_t skipY = std::max<int64_t>(0, -y0);
        const int64_t columns = std::min(tile.width(), width_ - x0) - skipX;
        const int64_t rows = std::min(tile.height(), height_ - y0);
        ++tiles_;
        if (columns <= 0 || rows <= skipY) {
            return;
        }
        for (int32_t p = 0; p < tile.planeCount() && p < static_cast<int32_t>(types_.size()); ++p) {
            const int64_t size = dataTypeSizeBytes(types_[static_cast<size_t>(p)]);
            for (int64_t y = skipY; y < rows; ++y) {
                const auto* row = static_cast<const uint8_t*>(tile.planeData(p)) + y * tile.planeRowStrideBytes(p);
                std::memcpy(
                    &planes_[static_cast<size_t>(p)][static_cast<size_t>(((y0 + y) * width_ + x0 + skipX) * size)],
                    row + skipX * size, static_cast<size_t>(columns * size));
            }
        }
    }
    void flush() override {}
    int64_t tilesWritten() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return tiles_;
    }

    Image image() const {
        std::lock_guard<std::mutex> lock(mutex_);
        Image out;
        out.width = width_;
        out.height = height_;
        out.types = types_;
        out.planes = planes_;
        return out;
    }

private:
    int64_t width_;
    int64_t height_;
    double downsample_;
    mutable std::mutex mutex_;
    std::vector<DataType> types_;
    std::vector<std::vector<uint8_t>> planes_;
    int64_t tiles_ = 0;
};

} // namespace

Image runEager(std::shared_ptr<slideio::Scene> scene, const PipelineSpec& spec, int32_t tileSize,
               int32_t workers, bool bindObjects) {
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(workers).build();
    const int sceneWidth = std::get<2>(scene->getRect());
    const int sceneHeight = std::get<3>(scene->getRect());
    Pipeline pipeline(scene, config, spec);
    if (bindObjects) {
        pipeline.bindLayer("objects", objectsLayer());
    }
    pipeline.validate();
    // At analysis level 0 the output is the scene's size. Pipeline::rect() goes
    // through the lazy read path, which refuses a global-context operation, so it
    // is asked only for a coarser analysis level.
    const Rect64 level =
        pipeline.analysisLevel() == 0 ? Rect64{0, 0, sceneWidth, sceneHeight} : pipeline.rect(0);
    AssemblingRasterSink sink(level.width, level.height,
                              static_cast<double>(sceneWidth) / static_cast<double>(level.width));
    pipeline.rasterSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return sink.image();
}

LayerId objectsLayer() { return LayerId(1); }

namespace {

// The object sink of a direct application: what the run's tile filter and
// finishing sink do to an object found whole in one tile.
class DirectObjectSink : public ObjectSink {
public:
    DirectObjectSink(const Operation& op, double pixelSizeMicrons, std::vector<ObjectRecord>& out,
                     std::vector<int64_t>& provenance, std::vector<std::vector<int64_t>>& provenanceLists)
        : op_(op), context_{pixelSizeMicrons, 0}, out_(out), provenance_(provenance),
          provenanceLists_(provenanceLists) {}

    using ObjectSink::emitTagged;
    void emit(const ObjectRecord& record) override { finish(record, {}); }
    bool emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t count, int64_t) override {
        return finish(record, std::vector<int64_t>(provenance, provenance + count));
    }
    using ObjectSink::emitTaggedOwned;
    bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        return emitTagged(record, provenance, count, joinKey);
    }
    void flush() override {}
    int64_t emittedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(out_.size());
    }

private:
    bool finish(const ObjectRecord& record, const std::vector<int64_t>& tags) {
        std::lock_guard<std::mutex> lock(mutex_);
        ObjectRecord finished(record);
        Polygon geometry = record.geometry();
        detail::normaliseRings(geometry);
        finished.setGeometry(geometry);
        ObjectFinishContext context = context_;
        context.provenance = tags.empty() ? -1 : tags.front();
        context.provenanceTags = tags.empty() ? nullptr : tags.data();
        context.provenanceTagCount = static_cast<int32_t>(tags.size());
        if (!op_.finishObject(finished, context)) {
            return false;
        }
        out_.push_back(std::move(finished));
        provenance_.push_back(context.provenance);
        provenanceLists_.push_back(tags);
        return true;
    }

    const Operation& op_;
    ObjectFinishContext context_;
    std::vector<ObjectRecord>& out_;
    std::vector<int64_t>& provenance_;
    std::vector<std::vector<int64_t>>& provenanceLists_;
    mutable std::mutex mutex_;
};

class CollectingSink : public ObjectSink {
public:
    using ObjectSink::emitTagged;
    void emit(const ObjectRecord& record) override { keep(record, {}, 0); }
    bool emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        keep(record, std::vector<int64_t>(provenance, provenance + count), joinKey);
        return true;
    }
    using ObjectSink::emitTaggedOwned;
    bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        return emitTagged(record, provenance, count, joinKey);
    }
    void flush() override {}
    int64_t emittedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(records_.size());
    }
    std::vector<ObjectRecord> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::move(records_);
    }
    // Each taken record's tags, empty for an untagged one; parallel to take().
    std::vector<std::vector<int64_t>> takeProvenance() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::move(provenance_);
    }
    // Each taken record's join key, 0 for a whole object; parallel to take().
    std::vector<int64_t> takeJoinKeys() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::move(joinKeys_);
    }

private:
    void keep(const ObjectRecord& record, std::vector<int64_t> tags, int64_t joinKey) {
        std::lock_guard<std::mutex> lock(mutex_);
        records_.push_back(record);
        provenance_.push_back(std::move(tags));
        joinKeys_.push_back(joinKey);
    }

    mutable std::mutex mutex_;
    std::vector<ObjectRecord> records_;
    std::vector<std::vector<int64_t>> provenance_;
    std::vector<int64_t> joinKeys_;
};

} // namespace

DirectObjects applyDirectObjects(Operation& op, const std::vector<DataType>& inputTypes,
                                 const std::vector<int32_t>& sourceChannels, int64_t width, int64_t height,
                                 const std::function<double(int32_t plane, int64_t x, int64_t y)>& pixel,
                                 double pixelSizeMicrons) {
    DirectObjects result;
    DirectObjectSink sink(op, pixelSizeMicrons, result.objects, result.provenance, result.provenanceLists);
    ObjectPlumbing plumbing;
    plumbing.sink = &sink;
    plumbing.fragments = [&result](const Polygon& fragment, LayerId, const IntensityPartial*, int32_t,
                                   int64_t joinKey, int64_t, const detail::ProvenanceTags& tags, bool) {
        result.fragments.push_back(fragment);
        result.fragmentKeys.push_back(joinKey);
        result.fragmentProvenance.push_back(tags.first());
        result.fragmentProvenanceLists.emplace_back(tags.data(), tags.data() + tags.count());
    };
    applyRaw(op, inputTypes, sourceChannels, width, height, encodePlanes(inputTypes, width, height, pixel),
             [](const ApplyCall& apply) { apply(); }, pixelSizeMicrons, &plumbing);
    return result;
}

namespace {

// Each raster bound under its name, with rasterLayer().
using NamedRasters = std::vector<std::pair<std::string, TileRasterSource*>>;

std::vector<ObjectRecord> runObjects(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                     int32_t tileSize, int32_t workers, TileRasterSource* anchors,
                                     AssemblingRasterSink* raster, int64_t* droppedPixels = nullptr,
                                     int64_t* truncatedObjects = nullptr, const NamedRasters* rasters = nullptr,
                                     std::vector<int64_t>* provenance = nullptr,
                                     std::vector<int64_t>* joinKeys = nullptr,
                                     RefinementCounts* counts = nullptr,
                                     std::vector<std::vector<int64_t>>* provenanceLists = nullptr) {
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(workers).build();
    Pipeline pipeline(scene, config, spec);
    pipeline.bindLayer("objects", objectsLayer());
    if (anchors != nullptr) {
        pipeline.auxiliaryRaster("anchors", anchors);
    }
    if (rasters != nullptr) {
        for (const auto& named : *rasters) {
            pipeline.auxiliaryRaster(named.first.c_str(), named.second, rasterLayer());
        }
    }
    if (raster != nullptr) {
        pipeline.rasterSink(raster);
    }
    CollectingSink sink;
    pipeline.runInto(sink, nullptr, CancellationToken());
    if (droppedPixels != nullptr) {
        *droppedPixels = pipeline.droppedPixelCount();
    }
    if (truncatedObjects != nullptr) {
        *truncatedObjects = pipeline.truncatedObjectCount();
    }
    if (counts != nullptr) {
        counts->removed = pipeline.removedObjectCount();
        counts->keptWhole = pipeline.keptWholeObjectCount();
        counts->oversize = pipeline.oversizeObjectCount();
        counts->merged = pipeline.mergedObjectCount();
    }
    std::vector<ObjectRecord> records = sink.take();
    std::vector<std::vector<int64_t>> tags = sink.takeProvenance();
    const std::vector<int64_t> keys = sink.takeJoinKeys();
    std::vector<size_t> order(records.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&records](size_t a, size_t b) { return records[a].id() < records[b].id(); });
    std::vector<ObjectRecord> sorted;
    sorted.reserve(records.size());
    if (provenance != nullptr) {
        provenance->clear();
    }
    if (joinKeys != nullptr) {
        joinKeys->clear();
    }
    if (provenanceLists != nullptr) {
        provenanceLists->clear();
    }
    for (const size_t i : order) {
        sorted.push_back(std::move(records[i]));
        if (provenance != nullptr) {
            provenance->push_back(tags[i].empty() ? -1 : tags[i].front());
        }
        if (provenanceLists != nullptr) {
            provenanceLists->push_back(std::move(tags[i]));
        }
        if (joinKeys != nullptr) {
            joinKeys->push_back(keys[i]);
        }
    }
    return sorted;
}

std::vector<Point64> ringOf(const Polygon& polygon, int32_t ring) {
    std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
    return points;
}

bool sameGeometry(const Polygon& a, const Polygon& b) {
    if (a.ringCount() != b.ringCount()) {
        return false;
    }
    for (int32_t r = 0; r < a.ringCount(); ++r) {
        if (a.ringIsHole(r) != b.ringIsHole(r)) {
            return false;
        }
        const std::vector<Point64> pa = ringOf(a, r);
        const std::vector<Point64> pb = ringOf(b, r);
        if (pa.size() != pb.size() || !std::equal(pa.begin(), pa.end(), pb.begin())) {
            return false;
        }
    }
    return true;
}

} // namespace

std::vector<ObjectRecord> runEagerObjects(std::shared_ptr<slideio::Scene> scene, const PipelineSpec& spec,
                                          int32_t tileSize, int32_t workers) {
    return runObjects(scene, spec, tileSize, workers, nullptr, nullptr);
}

CountedRun runEagerCounted(std::shared_ptr<slideio::Scene> scene, const PipelineSpec& spec, int32_t tileSize,
                           int32_t workers, TileRasterSource* anchors) {
    CountedRun run;
    run.objects = runObjects(scene, spec, tileSize, workers, anchors, nullptr, &run.droppedPixels,
                             &run.truncatedObjects);
    return run;
}

AnchorSource::AnchorSource(std::function<int64_t(int64_t, int64_t)> value, DataType type)
    : value_(std::move(value)), type_(type) {}

void AnchorSource::fillTile(BlockView& out) {
    // The block's origin in level pixels: its level-0 rect over its pixel size.
    const Rect64 rect = out.slideRect();
    const double pixelW = static_cast<double>(rect.width) / static_cast<double>(out.width());
    const double pixelH = static_cast<double>(rect.height) / static_cast<double>(out.height());
    const int64_t originX = std::llround(static_cast<double>(rect.x) / pixelW);
    const int64_t originY = std::llround(static_cast<double>(rect.y) / pixelH);
    const int64_t size = dataTypeSizeBytes(type_);
    for (int64_t y = 0; y < out.height(); ++y) {
        auto* row = static_cast<uint8_t*>(out.planeData(0)) + y * out.planeRowStrideBytes(0);
        for (int64_t x = 0; x < out.width(); ++x) {
            const int64_t v = value_(originX + x, originY + y);
            if (type_ == DataType::Int64) {
                std::memcpy(row + x * size, &v, sizeof v);
            } else if (type_ == DataType::Byte) {
                row[x] = static_cast<uint8_t>(v);
            } else {
                const auto narrow = static_cast<uint16_t>(v);
                std::memcpy(row + x * size, &narrow, sizeof narrow);
            }
        }
    }
}

DataType AnchorSource::planeType() const { return type_; }

int32_t AnchorSource::planeCount() const { return 1; }

EagerRun runEagerAll(std::shared_ptr<slideio::Scene> scene, const PipelineSpec& spec, int32_t tileSize,
                     int32_t workers, TileRasterSource* anchors) {
    // As runEager for a chain at analysis level 0, the only kind this serves:
    // the level is the scene's size.
    const int sceneWidth = std::get<2>(scene->getRect());
    const int sceneHeight = std::get<3>(scene->getRect());
    AssemblingRasterSink raster(sceneWidth, sceneHeight, 1.0);
    EagerRun run;
    run.objects = runObjects(scene, spec, tileSize, workers, anchors, &raster, &run.droppedPixels);
    run.raster = raster.image();
    return run;
}

std::vector<ObjectRecord> runWithAnchors(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                         int32_t tileSize, TileRasterSource& anchors, int32_t workers) {
    return runObjects(scene, spec, tileSize, workers, &anchors, nullptr);
}

LayerId rasterLayer() { return LayerId(2); }

std::vector<ObjectRecord> runWithRasters(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                         int32_t tileSize,
                                         const std::vector<std::pair<std::string, TileRasterSource*>>& rasters,
                                         int32_t workers, std::vector<int64_t>* provenance,
                                         std::vector<int64_t>* joinKeys, RefinementCounts* counts,
                                         int64_t* droppedPixels,
                                         std::vector<std::vector<int64_t>>* provenanceLists) {
    return runObjects(scene, spec, tileSize, workers, nullptr, nullptr, droppedPixels, nullptr, &rasters, provenance,
                      joinKeys, counts, provenanceLists);
}

std::string objectsDifference(const std::vector<ObjectRecord>& reference, const std::vector<ObjectRecord>& objects) {
    std::ostringstream out;
    out.precision(17);
    if (objects.size() != reference.size()) {
        out << objects.size() << " objects, " << reference.size() << " expected";
        return out.str();
    }
    for (size_t i = 0; i < reference.size(); ++i) {
        const ObjectRecord& want = reference[i];
        const ObjectRecord& got = objects[i];
        if (!(got.id() == want.id())) {
            out << "object " << i << ": a different id";
        } else if (got.layer() != want.layer()) {
            out << "object " << i << ": a different layer";
        } else if (!sameGeometry(got.geometry(), want.geometry())) {
            out << "object " << i << ": a different geometry";
        } else if (got.measurements().count() != want.measurements().count()) {
            out << "object " << i << ": " << got.measurements().count() << " measurements, "
                << want.measurements().count() << " expected";
        } else {
            for (int32_t k = 0; k < want.measurements().count(); ++k) {
                const Measurement m = want.measurements().at(k);
                Measurement found;
                if (!got.measurements().find(m.name(), found)) {
                    out << "object " << i << ": no " << m.name();
                    break;
                }
                if (found.value() != m.value()) {
                    out << "object " << i << ": " << m.name() << " is " << found.value() << ", " << m.value()
                        << " expected";
                    break;
                }
            }
        }
        if (out.tellp() > 0) {
            return out.str();
        }
    }
    return std::string();
}

void expectSameObjects(const std::vector<ObjectRecord>& reference, const std::vector<ObjectRecord>& objects,
                       const std::string& label) {
    const std::string difference = objectsDifference(reference, objects);
    EXPECT_TRUE(difference.empty()) << label << ": " << difference;
}

} // namespace slideio::processor::testing_support
