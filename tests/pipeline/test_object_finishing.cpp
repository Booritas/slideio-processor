// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-7, UR-EXT-4, UR-SEG-11, UR-SEG-18
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/core/raster_mask.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>

#include <pipeline/detail/finishing_sink.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/packed_anchor.hpp>
#include <pipeline/detail/pipeline_impl.hpp>
#include <pipeline/detail/restriction.hpp>
#include <pipeline/detail/tile_evaluator.hpp>
#include <pipeline/test_support/blob_scene.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>
#include <pipeline/test_support/test_operations.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

const LayerId kLayer{5};
const int32_t kTileSides[] = {64, 100, 257};

Configuration config(int32_t tileSide) {
    return ConfigurationBuilder().tileSize(tileSide, tileSide).tileSizeFromSlide(false).workerCount(4).build();
}

OperationParameters componentParameters(bool seams) {
    OperationParameters parameters;
    parameters.setBool("seams", seams);
    parameters.setBool("finishTag", true);
    return parameters;
}

std::vector<ObjectRecord> run(const std::shared_ptr<slideio::Scene>& scene, int32_t tileSide,
                              const PipelineSpec& spec, int64_t* droppedByFilter = nullptr) {
    Pipeline p(scene, config(tileSide), spec);
    p.bindLayer("objects", kLayer);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    if (droppedByFilter != nullptr) {
        *droppedByFilter = detail::PipelineAccess::impl(p).counters.droppedByFilter.load();
    }
    return sink.records();
}

std::vector<Point64> ringOf(const Polygon& polygon, int32_t ring) {
    std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
    return points;
}

std::vector<ObjectRecord> sortedById(std::vector<ObjectRecord> records) {
    std::sort(records.begin(), records.end(),
              [](const ObjectRecord& a, const ObjectRecord& b) { return a.id() < b.id(); });
    return records;
}

// Whether every record carries the finisher's tag.
::testing::AssertionResult allFinished(const std::vector<ObjectRecord>& records) {
    if (records.empty()) {
        return ::testing::AssertionFailure() << "no object reached the sink";
    }
    for (size_t i = 0; i < records.size(); ++i) {
        Measurement tag;
        if (!records[i].measurements().find("finished", tag) || tag.value() != 1.0) {
            return ::testing::AssertionFailure() << "object " << i << " of " << records.size() << " is not finished";
        }
    }
    return ::testing::AssertionSuccess();
}

// Whether two runs stored the same objects: ids, rings point for point and areas.
::testing::AssertionResult sameObjects(const std::vector<ObjectRecord>& expected,
                                       const std::vector<ObjectRecord>& actual) {
    if (expected.size() != actual.size()) {
        return ::testing::AssertionFailure() << actual.size() << " objects where " << expected.size()
                                             << " are expected";
    }
    const std::vector<ObjectRecord> e = sortedById(expected);
    const std::vector<ObjectRecord> a = sortedById(actual);
    for (size_t i = 0; i < e.size(); ++i) {
        if (e[i].id() != a[i].id()) {
            return ::testing::AssertionFailure() << "object " << i << ": the id differs";
        }
        if (e[i].geometry().ringCount() != a[i].geometry().ringCount()) {
            return ::testing::AssertionFailure() << "object " << i << ": the ring count differs";
        }
        for (int32_t r = 0; r < e[i].geometry().ringCount(); ++r) {
            if (ringOf(e[i].geometry(), r) != ringOf(a[i].geometry(), r)) {
                return ::testing::AssertionFailure() << "object " << i << ": ring " << r << " differs";
            }
        }
        Measurement ea;
        Measurement aa;
        if (!e[i].measurements().find("area", ea) || !a[i].measurements().find("area", aa) ||
            ea.value() != aa.value()) {
            return ::testing::AssertionFailure() << "object " << i << ": the area differs";
        }
    }
    return ::testing::AssertionSuccess();
}

std::shared_ptr<slideio::Scene> blobScene() {
    ts::registerTestOperations();
    return ts::makeBlobScene({{1000, 800, 0, 0}}, 0, ts::BlobChannels::Mask);
}

} // namespace

TEST(ObjectFinishing, EveryTileObjectIsFinished) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", componentParameters(false));
    for (int32_t side : kTileSides) {
        SCOPED_TRACE("tile side " + std::to_string(side));
        EXPECT_TRUE(allFinished(run(scene, side, spec)));
    }
}

TEST(ObjectFinishing, EveryMergedObjectIsFinished) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", componentParameters(true));
    const std::vector<ObjectRecord> reference = run(scene, 1000, spec);
    for (int32_t side : kTileSides) {
        SCOPED_TRACE("tile side " + std::to_string(side));
        const std::vector<ObjectRecord> records = run(scene, side, spec);
        EXPECT_TRUE(allFinished(records));
        EXPECT_TRUE(sameObjects(reference, records));
    }
}

TEST(ObjectFinishing, FinisherDiscardsMergedObject) {
    ts::registerTestOperations();
    OperationParameters parameters = componentParameters(true);
    parameters.setDouble("finishMinArea", 50.0);
    PipelineSpec spec;
    spec.operation("test.components", parameters);
    for (int32_t side : kTileSides) {
        SCOPED_TRACE("tile side " + std::to_string(side));
        // Two rectangles 10 rows high straddling the first vertical seam: 4 wide
        // (area 40) and 6 wide (area 60).
        const int64_t seam = side;
        const auto pixel = [seam](int, int64_t x, int64_t y) {
            const bool small = y >= 10 && y < 20 && x >= seam - 2 && x < seam + 2;
            const bool large = y >= 40 && y < 50 && x >= seam - 3 && x < seam + 3;
            return small || large ? 255.0 : 0.0;
        };
        const std::shared_ptr<slideio::Scene> scene =
            ts::makeSyntheticScene({{600, 300, 0, 0}}, {slideio::DataType::DT_Byte}, pixel);

        int64_t dropped = 0;
        const std::vector<ObjectRecord> records = run(scene, side, spec, &dropped);
        ASSERT_EQ(records.size(), 1u);
        Measurement area;
        ASSERT_TRUE(records.front().measurements().find("area", area));
        EXPECT_EQ(area.value(), 60.0);
        EXPECT_EQ(dropped, 1);
        EXPECT_TRUE(allFinished(records));

        int64_t droppedWhole = 0;
        EXPECT_TRUE(sameObjects(run(scene, 600, spec, &droppedWhole), records));
        EXPECT_EQ(droppedWhole, 1);
    }
}

TEST(ObjectFinishing, TileFilterCountsOnlyWhatFinishingKeeps) {
    ts::registerTestOperations();
    OperationParameters parameters = componentParameters(false);
    parameters.setDouble("finishMinArea", 50.0);
    const OperationPtr producer = OperationCatalog::instance().create("test.components", parameters);
    ts::CollectingObjectSink target;
    detail::FinishingSink finishing(target, {{kLayer, producer.get()}}, 0.0, 0, 1.0);
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&finishing, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters);

    // A record of `area` whose ring starts at its anchor (normalised) or not.
    const auto record = [](double area, bool normalised) {
        const std::vector<Point64> fromAnchor = {{10, 10}, {20, 10}, {20, 20}, {10, 20}};
        const std::vector<Point64> rotated = {{20, 10}, {20, 20}, {10, 20}, {10, 10}};
        const std::vector<Point64>& ring = normalised ? fromAnchor : rotated;
        Polygon polygon;
        polygon.addRing(ring.data(), static_cast<int32_t>(ring.size()), false);
        ObjectRecord r;
        r.setGeometry(polygon);
        r.setLayer(kLayer);
        r.measurements().set("area", area, MeasurementUnit::Dimensionless);
        return r;
    };
    for (const bool normalised : {true, false}) {
        filter.emit(record(10.0, normalised));
        filter.emit(record(100.0, normalised));
    }
    EXPECT_EQ(target.emittedCount(), 2);
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(finishing.emittedCount(), 2);
}

namespace {

// A sink noting, for each record, whether it arrived through emitOwned(), and
// keeping the records that did.
class OwnershipSink : public ObjectSink {
public:
    void emit(const ObjectRecord&) override { owned.push_back(false); }
    bool emitOwned(ObjectRecord&& record) override {
        owned.push_back(true);
        records.push_back(std::move(record));
        return true;
    }
    using ObjectSink::emitTagged;
    using ObjectSink::emitTaggedOwned;
    bool emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t count, int64_t) override {
        owned.push_back(false);
        tags.insert(tags.end(), provenance, provenance + count);
        records.push_back(record);
        return true;
    }
    bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t count, int64_t) override {
        owned.push_back(true);
        tags.insert(tags.end(), provenance, provenance + count);
        records.push_back(std::move(record));
        return true;
    }
    void flush() override {}
    int64_t emittedCount() const override { return static_cast<int64_t>(owned.size()); }

    std::vector<bool> owned;
    std::vector<int64_t> tags;  ///< Every tag of every tagged record, in arrival order.
    std::vector<ObjectRecord> records;
};

// A 10 x 10 square of area 100 on kLayer whose ring starts at its anchor
// (normalised) or not.
ObjectRecord squareRecord(bool normalised) {
    const std::vector<Point64> fromAnchor = {{10, 10}, {20, 10}, {20, 20}, {10, 20}};
    const std::vector<Point64> rotated = {{20, 10}, {20, 20}, {10, 20}, {10, 10}};
    const std::vector<Point64>& ring = normalised ? fromAnchor : rotated;
    Polygon polygon;
    polygon.addRing(ring.data(), static_cast<int32_t>(ring.size()), false);
    ObjectRecord r;
    r.setGeometry(polygon);
    r.setLayer(kLayer);
    r.measurements().set("area", 100.0, MeasurementUnit::Dimensionless);
    return r;
}

} // namespace

TEST(ObjectFinishing, OwnedRecordsAreNotCopied) {
    ts::registerTestOperations();
    OperationParameters parameters = componentParameters(false);
    parameters.setDouble("finishMinArea", 50.0);
    const OperationPtr producer = OperationCatalog::instance().create("test.components", parameters);
    OwnershipSink target;
    detail::FinishingSink finishing(target, {{kLayer, producer.get()}}, 0.0, 0, 1.0);
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&finishing, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters);

    for (const bool normalised : {false, true}) {
        filter.emit(squareRecord(normalised));
    }
    EXPECT_EQ(target.owned, (std::vector<bool>{true, true}));
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(finishing.emittedCount(), 2);

    // A record handed over not normalised is normalised in place and passed on.
    EXPECT_TRUE(filter.emitOwned(squareRecord(false)));
    EXPECT_EQ(target.owned, (std::vector<bool>{true, true, true}));
    ASSERT_EQ(target.records.size(), 3u);
    const std::vector<Point64> outer = ringOf(target.records.back().geometry(), 0);
    ASSERT_FALSE(outer.empty());
    EXPECT_TRUE(outer.front() == (Point64{10, 10}));
    EXPECT_TRUE(outer.front() == target.records.back().geometry().anchor());
    EXPECT_EQ(filter.emittedCount(), 3);
    EXPECT_EQ(finishing.emittedCount(), 3);
}

// A tagged record handed over through emitTaggedOwned() keeps its owner all the
// way: the tile filter normalises it in place and the finishing sink passes it on
// owned, with its tag; one handed over by reference arrives by reference.
TEST(ObjectFinishing, TaggedOwnedRecordsAreNotCopied) {
    OwnershipSink target;
    detail::FinishingSink finishing(target, {}, 0.0, 0, 1.0);
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&finishing, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters);

    EXPECT_TRUE(filter.emitTaggedOwned(squareRecord(false), 42, 0));
    EXPECT_TRUE(filter.emitTagged(squareRecord(true), 43, 0));
    EXPECT_EQ(target.owned, (std::vector<bool>{true, false}));
    EXPECT_EQ(target.tags, (std::vector<int64_t>{42, 43}));
    ASSERT_EQ(target.records.size(), 2u);
    const std::vector<Point64> outer = ringOf(target.records.front().geometry(), 0);
    ASSERT_FALSE(outer.empty());
    EXPECT_TRUE(outer.front() == (Point64{10, 10})) << "normalised in place";
    EXPECT_TRUE(outer.front() == target.records.front().geometry().anchor());
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(finishing.emittedCount(), 2);
}

// A producer asking for admission at the tag has a tagged object judged by its
// tag's level-0 anchor, not its own; an untagged one, and every object when it
// does not ask, by its own anchor.
TEST(ObjectFinishing, TaggedObjectIsAdmittedAtItsTag) {
    OwnershipSink target;
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&target, Rect64{50, 50, 100, 100}, nullptr, nullptr, counters, true);

    // The square is anchored at (10, 10), outside the tile; its tag lies inside.
    EXPECT_TRUE(filter.emitTagged(squareRecord(true), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_TRUE(filter.emitTaggedOwned(squareRecord(false), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_EQ(target.tags, (std::vector<int64_t>{detail::packAnchor(Point64{60, 60}),
                                                 detail::packAnchor(Point64{60, 60})}));
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(counters.droppedOutsideTile.load(), 0);

    // A tag outside the tile drops the object.
    EXPECT_FALSE(filter.emitTagged(squareRecord(true), detail::packAnchor(Point64{10, 10}), 0));
    EXPECT_EQ(counters.droppedOutsideTile.load(), 1);
    EXPECT_FALSE(filter.emitTaggedOwned(squareRecord(true), detail::packAnchor(Point64{150, 60}), 0));
    EXPECT_EQ(counters.droppedOutsideTile.load(), 2);

    // An untagged object, and the untagged emits, judge the object's own anchor.
    EXPECT_FALSE(filter.emitTagged(squareRecord(true), -1, 0));
    EXPECT_FALSE(filter.emitTaggedOwned(squareRecord(true), -1, 0));
    EXPECT_FALSE(filter.emitKept(squareRecord(true)));
    EXPECT_FALSE(filter.emitOwned(squareRecord(true)));
    EXPECT_EQ(counters.droppedOutsideTile.load(), 6);

    // Without admission at the tag, today's rule: the object's own anchor.
    detail::RunCounters plainCounters;
    detail::TileObjectFilter plain(&target, Rect64{50, 50, 100, 100}, nullptr, nullptr, plainCounters);
    EXPECT_FALSE(plain.emitTagged(squareRecord(true), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_FALSE(plain.emitTaggedOwned(squareRecord(true), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_EQ(plainCounters.droppedOutsideTile.load(), 2);
    EXPECT_EQ(plain.emittedCount(), 0);
}

// The tag's anchor passes the tile's mask and the run's ROI as an object's own
// anchor would.
TEST(ObjectFinishing, TagAdmissionHonoursMaskAndRoi) {
    OwnershipSink target;

    // A mask over the tile, set everywhere but at level-0 (60, 60).
    RasterMask mask(Rect64{50, 50, 100, 100}, 0, 1.0);
    for (int64_t y = 0; y < 100; ++y) {
        std::memset(mask.row(y), 255, 100);
    }
    mask.row(10)[10] = 0;
    detail::RunCounters counters;
    detail::TileObjectFilter masked(&target, Rect64{50, 50, 100, 100}, &mask, nullptr, counters, true);
    EXPECT_FALSE(masked.emitTagged(squareRecord(true), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_EQ(counters.droppedByRestriction.load(), 1);
    EXPECT_EQ(counters.droppedOutsideTile.load(), 0);
    EXPECT_TRUE(masked.emitTaggedOwned(squareRecord(true), detail::packAnchor(Point64{70, 70}), 0));
    EXPECT_EQ(counters.droppedByRestriction.load(), 1);

    // A run restricted to the ROI {0, 0, 65, 65}.
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", componentParameters(false));
    spec.restrictTo(Rect64{0, 0, 65, 65});
    Pipeline p(scene, config(256), spec);
    p.bindLayer("objects", kLayer);
    p.validate();
    auto& impl = detail::PipelineAccess::impl(p);
    const detail::RestrictionFilter roi(detail::PipelineAccess::plan(p), impl.spec, *impl.selector, impl.maskSource);
    ASSERT_TRUE(roi.restricted());
    detail::RunCounters roiCounters;
    detail::TileObjectFilter inRoi(&target, Rect64{50, 50, 100, 100}, nullptr, &roi, roiCounters, true);
    EXPECT_FALSE(inRoi.emitTagged(squareRecord(true), detail::packAnchor(Point64{70, 70}), 0));
    EXPECT_EQ(roiCounters.droppedByRestriction.load(), 1);
    EXPECT_TRUE(inRoi.emitTagged(squareRecord(true), detail::packAnchor(Point64{60, 60}), 0));
    EXPECT_EQ(roiCounters.droppedByRestriction.load(), 1);
    EXPECT_EQ(roiCounters.droppedOutsideTile.load(), 0);
}

// An operation asks its context whether the run keeps an object anchored at a
// level-0 point emitted from its tile, and gets the filter's own answer: the
// tile must hold the point, then the ROI, then the mask at its level pixel.
TEST(ObjectFinishing, ContextAdmitsAnchorAsTheFilterDoes) {
    RasterMask mask(Rect64{50, 50, 100, 100}, 0, 1.0);
    for (int64_t y = 0; y < 100; ++y) {
        std::memset(mask.row(y), 255, 100);
    }
    mask.row(10)[10] = 0;
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", componentParameters(false));
    spec.restrictTo(Rect64{0, 0, 65, 65});
    Pipeline p(scene, config(256), spec);
    p.bindLayer("objects", kLayer);
    p.validate();
    auto& impl = detail::PipelineAccess::impl(p);
    const detail::RestrictionFilter roi(detail::PipelineAccess::plan(p), impl.spec, *impl.selector, impl.maskSource);
    ASSERT_TRUE(roi.restricted());

    detail::OperationContextState state;
    state.tileRectAtLevel = state.tileRect = Rect64{50, 50, 100, 100};
    state.mask = &mask;
    state.restriction = &roi;
    const auto context = detail::OperationContextAccess::make(std::move(state));
    EXPECT_TRUE(context->admitsAnchor(Point64{62, 62}));
    EXPECT_FALSE(context->admitsAnchor(Point64{60, 60}));  // the mask is clear there
    EXPECT_FALSE(context->admitsAnchor(Point64{70, 70}));  // outside the ROI, the mask set
    EXPECT_FALSE(context->admitsAnchor(Point64{49, 62}));  // before the tile
    EXPECT_FALSE(context->admitsAnchor(Point64{62, 150})); // past the tile's bottom edge

    // Unrestricted and unmasked: the tile alone decides.
    detail::OperationContextState open;
    open.tileRectAtLevel = open.tileRect = Rect64{50, 50, 100, 100};
    const auto unrestricted = detail::OperationContextAccess::make(std::move(open));
    EXPECT_TRUE(unrestricted->admitsAnchor(Point64{149, 149}));
    EXPECT_FALSE(unrestricted->admitsAnchor(Point64{150, 149}));
}

TEST(ObjectFinishing, OperationWithoutFinishingIsPassedThrough) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    for (bool seams : {false, true}) {
        SCOPED_TRACE(seams ? "with seams" : "without seams");
        OperationParameters finishing = componentParameters(seams);
        finishing.setDouble("finishMinArea", 50.0);
        PipelineSpec finished;
        finished.operation("test.components", finishing);
        OperationParameters passing = finishing;
        passing.setBool("noFinishing", true);
        PipelineSpec passed;
        passed.operation("test.components", passing);

        // With finishing, objects are tagged, and without seams some
        // tile-clipped pieces fall below the minimum area.
        int64_t droppedFinishing = -1;
        EXPECT_TRUE(allFinished(run(scene, 100, finished, &droppedFinishing)));
        if (!seams) {
            ASSERT_GT(droppedFinishing, 0);
        }

        int64_t dropped = -1;
        const std::vector<ObjectRecord> records = run(scene, 100, passed, &dropped);
        ASSERT_FALSE(records.empty());
        for (size_t i = 0; i < records.size(); ++i) {
            Measurement tag;
            EXPECT_FALSE(records[i].measurements().find("finished", tag)) << "object " << i << " is finished";
        }
        EXPECT_EQ(dropped, 0);
    }
}

namespace {

// An operation overriding finishObject() alone.
class FinishOnlyOperation : public Operation {
public:
    const char* name() const override { return "test.finishOnly"; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::uniform(0); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}
    bool finishObject(ObjectRecord&, const ObjectFinishContext&) const override { return false; }

private:
    OperationParameters parameters_;
};

} // namespace

TEST(ObjectFinishing, FinishingIsTheDefault) {
    const FinishOnlyOperation operation;
    EXPECT_TRUE(operation.finishesObjects());

    // So the sink calls its finishObject(), which discards the record.
    ts::CollectingObjectSink target;
    std::atomic<int64_t> dropped{0};
    detail::FinishingSink finishing(target, {{kLayer, &operation}}, 0.0, 0, 1.0, &dropped);
    EXPECT_FALSE(finishing.emitKept(squareRecord(true)));
    EXPECT_EQ(target.emittedCount(), 0);
    EXPECT_EQ(dropped.load(), 1);
}

TEST(ObjectFinishing, TileObjectRingsAreNormalised) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec plain;
    plain.operation("test.components", componentParameters(false));
    OperationParameters rotate = componentParameters(false);
    rotate.setBool("rotateRings", true);
    PipelineSpec rotated;
    rotated.operation("test.components", rotate);

    const std::vector<ObjectRecord> records = run(scene, 100, rotated);
    ASSERT_FALSE(records.empty());
    for (size_t i = 0; i < records.size(); ++i) {
        const Polygon& polygon = records[i].geometry();
        const std::vector<Point64> outer = ringOf(polygon, 0);
        ASSERT_FALSE(outer.empty());
        const Point64 anchor = polygon.anchor();
        EXPECT_TRUE(outer.front().x == anchor.x && outer.front().y == anchor.y)
            << "object " << i << " does not start at its anchor";
    }
    EXPECT_TRUE(sameObjects(run(scene, 100, plain), records));
}

TEST(ObjectFinishing, TwoProducersOnOneLayerRefused) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", OperationParameters());
    spec.operation("test.components", OperationParameters());
    Pipeline p(scene, config(100), spec);
    p.bindLayer("objects", kLayer);
    try {
        p.validate();
        FAIL() << "validate() accepted two producers on one layer";
    } catch (const InvalidArgumentError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find("test.components"), std::string::npos) << message;
        EXPECT_NE(message.find("\"objects\""), std::string::npos) << message;
    }
}

TEST(ObjectFinishing, ObjectProducerFollowedByHaloRefused) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", OperationParameters());
    OperationParameters box;
    box.setInt("radius", 1);
    spec.operation("test.boxMean", box);
    Pipeline p(scene, config(100), spec);
    p.bindLayer("objects", kLayer);
    try {
        p.validate();
        FAIL() << "validate() accepted an object producer followed by a halo";
    } catch (const InvalidArgumentError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find("test.components"), std::string::npos) << message;
    }
}

TEST(ObjectFinishing, ObjectProducerFollowedByPointOpAccepted) {
    const std::shared_ptr<slideio::Scene> scene = blobScene();
    PipelineSpec spec;
    spec.operation("test.components", OperationParameters());
    spec.operation("test.threshold", OperationParameters());
    Pipeline p(scene, config(100), spec);
    p.bindLayer("objects", kLayer);
    EXPECT_NO_THROW(p.validate());
}

namespace {

// An object producer noting the provenance and join key each finishObject() call
// sees, discarding records whose area is below 50.
class ProvenanceRecorder : public Operation {
public:
    const char* name() const override { return "test.provenanceRecorder"; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext&) override {}
    bool producesObjects() const override { return true; }
    bool finishesObjects() const override { return true; }
    bool finishObject(ObjectRecord& record, const ObjectFinishContext& context) const override {
        seen.emplace_back(context.provenance, context.joinKey);
        Measurement area;
        return record.measurements().find("area", area) && area.value() >= 50.0;
    }

    mutable std::vector<std::pair<int64_t, int64_t>> seen;

private:
    OperationParameters parameters_;
};

// A sink keeping the tags, the first of them and the join key of each record it
// receives; an untagged record is kept as (-1, 0) with no tags.
class TagSink : public ObjectSink {
public:
    using ObjectSink::emitTagged;
    void emit(const ObjectRecord&) override {
        tags.emplace_back(-1, 0);
        lists.emplace_back();
    }
    bool emitTagged(const ObjectRecord&, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        tags.emplace_back(count > 0 ? provenance[0] : -1, joinKey);
        lists.emplace_back(provenance, provenance + count);
        return true;
    }
    bool emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        return emitTagged(record, provenance, count, joinKey);
    }
    using ObjectSink::emitTaggedOwned;
    void flush() override {}
    int64_t emittedCount() const override { return static_cast<int64_t>(tags.size()); }

    std::vector<std::pair<int64_t, int64_t>> tags;
    std::vector<std::vector<int64_t>> lists;
};

} // namespace

TEST(ObjectFinishing, FinishContextSeesProvenanceAndJoinKey) {
    using Tag = std::pair<int64_t, int64_t>;
    ProvenanceRecorder producer;
    TagSink target;
    detail::FinishingSink finishing(target, {{kLayer, &producer}}, 0.0, 0, 1.0);
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&finishing, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters);

    // Straight into the finishing sink, as the seam merger emits, and through the
    // tile filter, as an operation emits.
    EXPECT_TRUE(finishing.emitTagged(squareRecord(true), 77, 5));
    EXPECT_TRUE(filter.emitTagged(squareRecord(false), 78, 0));
    filter.emit(squareRecord(true));
    EXPECT_EQ(producer.seen, (std::vector<Tag>{{77, 5}, {78, 0}, {-1, 0}}));
    EXPECT_EQ(target.tags, (std::vector<Tag>{{77, 5}, {78, 0}, {-1, 0}}));
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(finishing.emittedCount(), 3);

    // A tagged record the finisher discards reaches no target and is not counted.
    ObjectRecord small = squareRecord(true);
    small.measurements().set("area", 10.0, MeasurementUnit::Dimensionless);
    EXPECT_FALSE(filter.emitTagged(small, 79, 0));
    EXPECT_EQ(producer.seen.back(), (Tag{79, 0}));
    EXPECT_EQ(target.tags.size(), 3u);
    EXPECT_EQ(filter.emittedCount(), 2);
    EXPECT_EQ(finishing.emittedCount(), 3);

    // A tagged record outside the tile is dropped before finishing.
    ObjectRecord outside;
    const Point64 far[] = {{200, 200}, {210, 200}, {210, 210}, {200, 210}};
    Polygon polygon;
    polygon.addRing(far, 4, false);
    outside.setGeometry(polygon);
    outside.setLayer(kLayer);
    EXPECT_FALSE(filter.emitTagged(outside, 80, 0));
    EXPECT_EQ(producer.seen.size(), 4u);
}

namespace {

// An object producer noting every tag each finishObject() call sees.
class TagListRecorder : public ProvenanceRecorder {
public:
    bool finishObject(ObjectRecord&, const ObjectFinishContext& context) const override {
        lists.emplace_back(context.provenanceTags, context.provenanceTags + context.provenanceTagCount);
        firsts.push_back(context.provenance);
        return true;
    }

    mutable std::vector<std::vector<int64_t>> lists;
    mutable std::vector<int64_t> firsts;
};

// A sink overriding only the single-tag emitTagged() and emitKept(), noting how
// each record arrived.
class SingleTagSink : public ObjectSink {
public:
    using ObjectSink::emitTagged;
    void emit(const ObjectRecord&) override { arrivals.emplace_back("emit"); }
    bool emitKept(const ObjectRecord&) override {
        arrivals.emplace_back("kept");
        return true;
    }
    bool emitTagged(const ObjectRecord&, int64_t provenance, int64_t joinKey) override {
        arrivals.push_back("tagged " + std::to_string(provenance) + " " + std::to_string(joinKey));
        return true;
    }
    void flush() override {}
    int64_t emittedCount() const override { return static_cast<int64_t>(arrivals.size()); }

    std::vector<std::string> arrivals;
};

} // namespace

TEST(ObjectFinishing, FinishContextSeesEveryTag) {
    TagListRecorder producer;
    TagSink target;
    detail::FinishingSink finishing(target, {{kLayer, &producer}}, 0.0, 0, 1.0);
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&finishing, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters);
    detail::OperationContextState state;
    state.objectSink = &filter;
    const auto context = detail::makeOperationContext(std::move(state));

    const int64_t tags[] = {7, 3, 3, -1};
    context->emitObject(squareRecord(true), tags, 4);
    context->emitObject(squareRecord(false), tags, 4);
    ObjectRecord owned = squareRecord(true);
    context->emitObject(std::move(owned), 9);
    context->emitObject(squareRecord(true), -1);

    const std::vector<std::vector<int64_t>> expected{{3, 7}, {3, 7}, {9}, {}};
    EXPECT_EQ(producer.lists, expected);
    EXPECT_EQ(producer.firsts, (std::vector<int64_t>{3, 3, 9, -1}));
    EXPECT_EQ(target.lists, expected) << "the finishing sink passes the list on";

    EXPECT_THROW(context->emitObject(squareRecord(true), tags, -1), InvalidArgumentError);
    EXPECT_THROW(context->emitObject(squareRecord(true), nullptr, 2), InvalidArgumentError);
}

TEST(ObjectFinishing, DefaultListFormDegradesToTheSingleTagForm) {
    SingleTagSink sink;
    ObjectSink& base = sink;
    const int64_t tags[] = {77, 78};
    EXPECT_TRUE(base.emitTagged(squareRecord(true), tags, 1, 5));
    EXPECT_TRUE(base.emitTagged(squareRecord(true), nullptr, 0, 5));
    EXPECT_TRUE(base.emitTagged(squareRecord(true), tags, 2, 5));
    EXPECT_TRUE(base.emitTaggedOwned(squareRecord(true), tags, 1, 6));
    EXPECT_TRUE(base.emitTaggedOwned(squareRecord(true), nullptr, 0, 6));
    EXPECT_TRUE(base.emitTaggedOwned(squareRecord(true), tags, 2, 6));
    EXPECT_EQ(sink.arrivals,
              (std::vector<std::string>{"tagged 77 5", "kept", "kept", "tagged 77 6", "kept", "kept"}));
}

namespace {

// A sink noting how each record arrived: "owned", "tagged p k" or "tagged-owned p k".
class ArrivalSink : public ObjectSink {
public:
    void emit(const ObjectRecord&) override { arrivals.emplace_back("copied"); }
    bool emitOwned(ObjectRecord&&) override {
        arrivals.emplace_back("owned");
        return true;
    }
    using ObjectSink::emitTagged;
    using ObjectSink::emitTaggedOwned;
    bool emitTagged(const ObjectRecord&, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        arrivals.push_back("tagged " + joined(provenance, count) + " " + std::to_string(joinKey));
        return true;
    }
    bool emitTaggedOwned(ObjectRecord&&, const int64_t* provenance, int32_t count, int64_t joinKey) override {
        arrivals.push_back("tagged-owned " + joined(provenance, count) + " " + std::to_string(joinKey));
        return true;
    }
    void flush() override {}
    int64_t emittedCount() const override { return static_cast<int64_t>(arrivals.size()); }

    std::vector<std::string> arrivals;

private:
    // The tags, comma-separated.
    static std::string joined(const int64_t* tags, int32_t count) {
        std::string text;
        for (int32_t i = 0; i < count; ++i) {
            text += (i == 0 ? "" : ",") + std::to_string(tags[i]);
        }
        return text;
    }
};

} // namespace

// A record handed over with emitTaggedOwned() is finished in place and passed
// on owned: untagged through emitOwned(), tagged through emitTaggedOwned(); the
// finishing context sees the tag either way, and a sink that overrides neither
// receives it through emitTagged().
TEST(ObjectFinishing, OwnedTaggedRecordIsFinishedInPlace) {
    using Tag = std::pair<int64_t, int64_t>;
    ProvenanceRecorder producer;
    ArrivalSink target;
    detail::FinishingSink finishing(target, {{kLayer, &producer}}, 0.0, 0, 1.0);
    EXPECT_TRUE(finishing.emitTaggedOwned(squareRecord(true), -1, 5));
    EXPECT_TRUE(finishing.emitTaggedOwned(squareRecord(true), 77, 5));
    EXPECT_EQ(producer.seen, (std::vector<Tag>{{-1, 5}, {77, 5}}));
    EXPECT_EQ(target.arrivals, (std::vector<std::string>{"owned", "tagged-owned 77 5"}));
    EXPECT_EQ(finishing.emittedCount(), 2);

    // Without a producer the record passes straight on, owned.
    ArrivalSink plain;
    detail::FinishingSink pass(plain, {}, 0.0, 0, 1.0);
    EXPECT_TRUE(pass.emitTaggedOwned(squareRecord(true), -1, 5));
    EXPECT_TRUE(pass.emitTaggedOwned(squareRecord(true), 78, 0));
    EXPECT_EQ(plain.arrivals, (std::vector<std::string>{"owned", "tagged-owned 78 0"}));

    // The default of emitTaggedOwned() is emitTagged(): a sink overriding only
    // the single-tag form of that still sees the tag.
    SingleTagSink fallback;
    detail::FinishingSink toFallback(fallback, {{kLayer, &producer}}, 0.0, 0, 1.0);
    EXPECT_TRUE(toFallback.emitTaggedOwned(squareRecord(true), 79, 2));
    EXPECT_EQ(fallback.arrivals, (std::vector<std::string>{"tagged 79 2"}));
}

namespace {

const LayerId kRawLayer{4};

// One Byte plane of zeros: the auxiliary a tagging producer names.
class ZeroSource : public TileRasterSource {
public:
    void fillTile(BlockView& out) override {
        for (int64_t y = 0; y < out.height(); ++y) {
            std::memset(static_cast<uint8_t*>(out.planeData(0)) + y * out.planeRowStrideBytes(0), 0,
                        static_cast<size_t>(out.width()));
        }
    }
    DataType planeType() const override { return DataType::Byte; }
    int32_t planeCount() const override { return 1; }
};

// An object sink noting, in a flag shared with an edge sink, that it was flushed.
class FlaggingObjectSink : public ts::CollectingObjectSink {
public:
    explicit FlaggingObjectSink(std::atomic<bool>& flushed) : flushed_(flushed) {}
    void flush() override { flushed_ = true; }

private:
    std::atomic<bool>& flushed_;
};

// An edge sink keeping every derived-from and parent pair, and whether the
// object sink had been flushed when each derived-from pair arrived.
class CountingEdgeSink : public EdgeSink {
public:
    explicit CountingEdgeSink(const std::atomic<bool>* objectsFlushed = nullptr) : objectsFlushed_(objectsFlushed) {}
    void assertParent(ObjectId child, ObjectId parent) override {
        std::lock_guard<std::mutex> lock(mutex_);
        parents.emplace_back(child, parent);
    }
    void assertDerivedFrom(ObjectId derived, ObjectId primitive) override {
        std::lock_guard<std::mutex> lock(mutex_);
        derivedFrom.emplace_back(derived, primitive);
        afterObjectFlush.push_back(objectsFlushed_ != nullptr && objectsFlushed_->load());
    }
    void flush() override { flushed = true; }
    int64_t assertedCount() const override { return static_cast<int64_t>(derivedFrom.size() + parents.size()); }

    std::vector<std::pair<ObjectId, ObjectId>> derivedFrom;
    std::vector<std::pair<ObjectId, ObjectId>> parents;  ///< (child, parent).
    std::vector<bool> afterObjectFlush;
    bool flushed = false;

private:
    const std::atomic<bool>* objectsFlushed_;
    std::mutex mutex_;
};

// Four foreground runs, one per row, in a 200 x 100 Byte scene.
double fourRuns(int, int64_t x, int64_t y) {
    const bool run = (y == 10 && x >= 10 && x < 20) || (y == 20 && x >= 30 && x < 40) ||
                     (y == 30 && x >= 50 && x < 60) || (y == 40 && x >= 70 && x < 80);
    return run ? 255.0 : 0.0;
}

std::shared_ptr<slideio::Scene> runScene() {
    ts::registerTestOperations();
    return ts::makeSyntheticScene({{200, 100, 0, 0}}, {slideio::DataType::DT_Byte}, fourRuns);
}

OperationParameters taggingParameters(int64_t provenance, int64_t tagged, bool untraced = false,
                                      const char* edge = nullptr, int64_t offsetY = 0, bool seams = false) {
    OperationParameters parameters;
    parameters.setInt("provenance", provenance);
    parameters.setInt("tagged", tagged);
    parameters.setBool("untraced", untraced);
    if (edge != nullptr) {
        parameters.setString("edge", edge);
    }
    if (offsetY != 0) {
        parameters.setInt("offsetY", offsetY);
    }
    if (seams) {
        parameters.setBool("seams", true);
    }
    return parameters;
}

PipelineSpec taggingSpec(int64_t provenance, int64_t tagged, bool untraced = false, const char* edge = nullptr,
                         int64_t offsetY = 0, bool seams = false) {
    PipelineSpec spec;
    spec.operation("test.tagging", taggingParameters(provenance, tagged, untraced, edge, offsetY, seams));
    return spec;
}

std::vector<std::pair<ObjectId, ObjectId>> sortedEdges(std::vector<std::pair<ObjectId, ObjectId>> edges) {
    std::sort(edges.begin(), edges.end(),
              [](const std::pair<ObjectId, ObjectId>& a, const std::pair<ObjectId, ObjectId>& b) {
                  return a.first < b.first;
              });
    return edges;
}

} // namespace

TEST(Provenance, StoredTaggedObjectsGetOneEdgeEach) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    // The first three runs are tagged 5, 6 and 7; the fourth is untagged.
    Pipeline p(scene, config(256), taggingSpec(5, 3));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());

    ASSERT_EQ(sink.emittedCount(), 4);
    const std::vector<std::pair<ObjectId, ObjectId>> expected{
        {ObjectId::fromAnchor(kLayer, Point64{10, 10}), ObjectId::fromAnchor(kRawLayer, detail::unpackAnchor(5))},
        {ObjectId::fromAnchor(kLayer, Point64{30, 20}), ObjectId::fromAnchor(kRawLayer, detail::unpackAnchor(6))},
        {ObjectId::fromAnchor(kLayer, Point64{50, 30}), ObjectId::fromAnchor(kRawLayer, detail::unpackAnchor(7))},
    };
    const auto actual = sortedEdges(edges.derivedFrom);
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_TRUE(actual[i].first == expected[i].first) << "edge " << i;
        EXPECT_TRUE(actual[i].second == expected[i].second) << "edge " << i;
    }
    EXPECT_EQ(p.provenanceEdgeCount(), 3);
    EXPECT_TRUE(edges.flushed);

    // A second run starts from an empty buffer: three more edges, not six.
    p.runInto(sink, nullptr, CancellationToken());
    EXPECT_EQ(edges.derivedFrom.size(), 6u);
    EXPECT_EQ(p.provenanceEdgeCount(), 3);

    // Untagged objects get no edge.
    CountingEdgeSink none;
    Pipeline untagged(scene, config(256), taggingSpec(-1, -1));
    untagged.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&none);
    ts::CollectingObjectSink untaggedSink;
    untagged.runInto(untaggedSink, nullptr, CancellationToken());
    EXPECT_EQ(untaggedSink.emittedCount(), 4);
    EXPECT_TRUE(none.derivedFrom.empty());
    EXPECT_EQ(untagged.provenanceEdgeCount(), 0);
}

namespace {

const int64_t kAnchorA = detail::packAnchor(Point64{10, 10});
const int64_t kAnchorB = detail::packAnchor(Point64{30, 20});
const int64_t kAnchorC = detail::packAnchor(Point64{50, 30});

// Emits one square per tile, tagged with three anchors given out of order, or
// with two when its edge is Contains.
class ListTaggingOperation : public Operation {
public:
    explicit ListTaggingOperation(EmitEdge edge) : edge_(edge) {}
    const char* name() const override {
        return edge_ == EmitEdge::Contains ? "test.listTaggingContains" : "test.listTagging";
    }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet().add(DataType::Byte); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType) const override { return DataType::Byte; }
    const OperationParameters& parameters() const override { return parameters_; }
    void apply(OperationContext& context) override {
        ObjectRecord record = squareRecord(true);
        record.setLayer(context.targetLayer());
        const int64_t tags[] = {kAnchorC, kAnchorA, kAnchorB};
        context.emitObject(record, tags, edge_ == EmitEdge::Contains ? 2 : 3);
    }
    bool producesObjects() const override { return true; }
    bool finishesObjects() const override { return false; }
    const char* provenanceBinding() const override { return "raw"; }
    EmitEdge provenanceEdge() const override { return edge_; }

private:
    EmitEdge edge_;
    OperationParameters parameters_;
};

PipelineSpec listTaggingSpec(EmitEdge edge) {
    ts::registerTestOperations();
    const OperationFactoryPtr factory = std::make_shared<ts::PrototypeFactory>(
        edge == EmitEdge::Contains
            ? [](const OperationParameters&) -> OperationPtr {
                  return std::make_shared<ListTaggingOperation>(EmitEdge::Contains);
              }
            : [](const OperationParameters&) -> OperationPtr {
                  return std::make_shared<ListTaggingOperation>(EmitEdge::DerivedFrom);
              },
        "Analytic: one fixed square per tile", "O(1)");
    OperationCatalog& catalog = OperationCatalog::instance();
    if (!catalog.isRegistered(factory->name())) {
        catalog.registerFactory(factory);
    }
    PipelineSpec spec;
    spec.operation(factory->name(), OperationParameters());
    return spec;
}

} // namespace

TEST(Provenance, ListTaggedObjectGetsOneEdgePerTag) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    Pipeline p(scene, config(256), listTaggingSpec(EmitEdge::DerivedFrom));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());

    ASSERT_EQ(sink.emittedCount(), 1);
    const ObjectId derived = ObjectId::fromAnchor(kLayer, Point64{10, 10});
    std::vector<ObjectId> primitives;
    for (const auto& edge : edges.derivedFrom) {
        EXPECT_TRUE(edge.first == derived);
        primitives.push_back(edge.second);
    }
    std::sort(primitives.begin(), primitives.end());
    std::vector<ObjectId> expected{ObjectId::fromAnchor(kRawLayer, Point64{10, 10}),
                                   ObjectId::fromAnchor(kRawLayer, Point64{30, 20}),
                                   ObjectId::fromAnchor(kRawLayer, Point64{50, 30})};
    std::sort(expected.begin(), expected.end());
    EXPECT_TRUE(primitives == expected) << primitives.size() << " edges";
    EXPECT_TRUE(edges.parents.empty());
    EXPECT_EQ(p.provenanceEdgeCount(), 3);
}

TEST(ObjectFinishing, AdmitAtTagRefusesSeveralTags) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    Pipeline p(scene, config(256), listTaggingSpec(EmitEdge::Contains));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    try {
        p.runInto(sink, nullptr, CancellationToken());
        FAIL() << "a producer admitting at its tag emitted two tags";
    } catch (const TileError& e) {
        // The run reports the InternalError of the tile as its cause.
        const std::string message = e.what();
        EXPECT_NE(message.find("admitting at its tag"), std::string::npos) << message;
        EXPECT_NE(message.find("2 tags"), std::string::npos) << message;
    }

    // At the filter itself it is an InternalError; one tag, however often it is
    // given, is not several.
    OwnershipSink target;
    detail::RunCounters counters;
    detail::TileObjectFilter filter(&target, Rect64{0, 0, 100, 100}, nullptr, nullptr, counters, true);
    const int64_t several[] = {kAnchorA, kAnchorB};
    EXPECT_THROW(filter.emitTagged(squareRecord(true), several, 2, 0), InternalError);
    EXPECT_THROW(filter.emitTaggedOwned(squareRecord(true), several, 2, 0), InternalError);
    const int64_t repeated[] = {kAnchorA, kAnchorA, -1};
    EXPECT_TRUE(filter.emitTagged(squareRecord(true), repeated, 3, 0));
    EXPECT_EQ(target.tags, (std::vector<int64_t>{kAnchorA}));
}

TEST(Provenance, ProducerWithoutABindingAssertsNoEdge) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    CountingEdgeSink edges;
    Pipeline p(scene, config(256), taggingSpec(5, -1, true));
    p.bindLayer("objects", kLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    EXPECT_EQ(sink.emittedCount(), 4);
    EXPECT_TRUE(edges.derivedFrom.empty());
    EXPECT_EQ(p.provenanceEdgeCount(), 0);
}

TEST(Provenance, ContainsTagAssertsAParentEdgeFromTheTaggedObject) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    // Only the first run is tagged: packed(10, 10) on the bound layer.
    const int64_t packed = detail::packAnchor(Point64{10, 10});
    Pipeline p(scene, config(256), taggingSpec(packed, 1, false, "Contains"));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());

    ASSERT_EQ(sink.emittedCount(), 4);
    ASSERT_EQ(edges.parents.size(), 1u);
    // The tagged object is the child, the stored object its parent.
    EXPECT_TRUE(edges.parents[0].first == ObjectId::fromAnchor(kRawLayer, Point64{10, 10}));
    EXPECT_TRUE(edges.parents[0].second == ObjectId::fromAnchor(kLayer, Point64{10, 10}));
    EXPECT_TRUE(edges.derivedFrom.empty());
    EXPECT_EQ(edges.assertedCount(), 1);
    // provenanceEdgeCount() counts derived-from edges only.
    EXPECT_EQ(p.provenanceEdgeCount(), 0);
    EXPECT_TRUE(edges.flushed);
}

TEST(Provenance, NoEdgeTagAssertsNothing) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    Pipeline p(scene, config(256), taggingSpec(5, -1, false, "NoEdge"));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    EXPECT_EQ(sink.emittedCount(), 4);
    EXPECT_TRUE(edges.parents.empty());
    EXPECT_TRUE(edges.derivedFrom.empty());
    EXPECT_EQ(p.provenanceEdgeCount(), 0);
}

TEST(Provenance, DerivedFromIsTheDefaultEdgeAndUnknownSpellingsAreRefused) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    CountingEdgeSink edges;
    Pipeline p(scene, config(256), taggingSpec(5, -1, false, "DerivedFrom"));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    EXPECT_EQ(edges.derivedFrom.size(), 4u);
    EXPECT_TRUE(edges.parents.empty());
    EXPECT_EQ(p.provenanceEdgeCount(), 4);

    OperationParameters parameters;
    parameters.setString("edge", "Parent");
    EXPECT_THROW(ts::makeTaggingFactory()->create(parameters), InvalidArgumentError);
}

TEST(Provenance, EdgesAreAssertedAfterTheObjectFlush) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    std::atomic<bool> objectsFlushed{false};
    CountingEdgeSink edges(&objectsFlushed);
    Pipeline p(scene, config(64), taggingSpec(5, -1));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    FlaggingObjectSink sink(objectsFlushed);
    p.runInto(sink, nullptr, CancellationToken());
    ASSERT_EQ(edges.afterObjectFlush.size(), 4u);
    for (size_t i = 0; i < edges.afterObjectFlush.size(); ++i) {
        EXPECT_TRUE(edges.afterObjectFlush[i]) << "edge " << i << " was asserted before the object flush";
    }
    EXPECT_TRUE(edges.flushed);
}

namespace {

// One foreground run, x 10 to 19 on row 80, in a 64 x 128 Byte scene: two
// 64 x 64 tiles, the run in the lower one.
double lowerRun(int, int64_t x, int64_t y) { return (y == 80 && x >= 10 && x < 20) ? 255.0 : 0.0; }

} // namespace

// A Contains producer's object is owned by the tile holding its tag's anchor:
// the lower tile emits a square moved into the upper tile, tagged at its run.
// A DerivedFrom producer's same object is judged by its own anchor and dropped.
TEST(Provenance, TagAdmissionMakesTheTaggingTileTheOwner) {
    ts::registerTestOperations();
    const std::shared_ptr<slideio::Scene> scene =
        ts::makeSyntheticScene({{64, 128, 0, 0}}, {slideio::DataType::DT_Byte}, lowerRun);
    ZeroSource raw;
    const int64_t tag = detail::packAnchor(Point64{10, 80});

    CountingEdgeSink edges;
    Pipeline p(scene, config(64), taggingSpec(tag, 1, false, "Contains", -70));
    p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    ASSERT_EQ(detail::PipelineAccess::plan(p).grid.tileCount(), 2);
    ASSERT_EQ(sink.emittedCount(), 1);
    EXPECT_TRUE(sink.records()[0].geometry().anchor() == (Point64{10, 10}));
    EXPECT_EQ(detail::PipelineAccess::impl(p).counters.droppedOutsideTile.load(), 0);
    ASSERT_EQ(edges.parents.size(), 1u);
    EXPECT_TRUE(edges.parents[0].first == ObjectId::fromAnchor(kRawLayer, Point64{10, 80}));
    EXPECT_TRUE(edges.parents[0].second == ObjectId::fromAnchor(kLayer, Point64{10, 10}));

    Pipeline derived(scene, config(64), taggingSpec(tag, 1, false, "DerivedFrom", -70));
    derived.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer);
    ts::CollectingObjectSink derivedSink;
    derived.runInto(derivedSink, nullptr, CancellationToken());
    EXPECT_EQ(derivedSink.emittedCount(), 0);
    EXPECT_EQ(detail::PipelineAccess::impl(derived).counters.droppedOutsideTile.load(), 1);
}

// Admission at the tag is each producer's own. In one run, a Contains
// producer's objects are judged by their tags, and a DerivedFrom producer's
// by their own anchors, wherever its tags point: the second producer below
// tags the run where it lies, in the lower tile, with an anchor in the upper
// tile, and the lower tile keeps it.
TEST(Provenance, TagAdmissionIsPerProducer) {
    ts::registerTestOperations();
    const std::shared_ptr<slideio::Scene> scene =
        ts::makeSyntheticScene({{64, 128, 0, 0}}, {slideio::DataType::DT_Byte}, lowerRun);
    ZeroSource raw;
    const LayerId kDerivedLayer{6};
    PipelineSpec spec;
    OperationParameters cells = taggingParameters(detail::packAnchor(Point64{10, 80}), 1, false, "Contains", -70);
    cells.setString("targetLayer", "cells");
    spec.operation("test.tagging", cells);
    OperationParameters derived = taggingParameters(detail::packAnchor(Point64{10, 10}), 1, false, "DerivedFrom");
    derived.setString("targetLayer", "derived");
    spec.operation("test.tagging", derived);

    CountingEdgeSink edges;
    Pipeline p(scene, config(64), spec);
    p.bindLayer("cells", kLayer).bindLayer("derived", kDerivedLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
    ts::CollectingObjectSink sink;
    p.runInto(sink, nullptr, CancellationToken());
    ASSERT_EQ(detail::PipelineAccess::plan(p).grid.tileCount(), 2);
    EXPECT_EQ(detail::PipelineAccess::impl(p).counters.droppedOutsideTile.load(), 0);
    ASSERT_EQ(sink.emittedCount(), 2);
    const auto stored = [&sink](ObjectId id) {
        for (const ObjectRecord& record : sink.records()) {
            if (record.id() == id) {
                return true;
            }
        }
        return false;
    };
    EXPECT_TRUE(stored(ObjectId::fromAnchor(kLayer, Point64{10, 10})));
    EXPECT_TRUE(stored(ObjectId::fromAnchor(kDerivedLayer, Point64{10, 80})));
    ASSERT_EQ(edges.parents.size(), 1u);
    EXPECT_TRUE(edges.parents[0].first == ObjectId::fromAnchor(kRawLayer, Point64{10, 80}));
    EXPECT_TRUE(edges.parents[0].second == ObjectId::fromAnchor(kLayer, Point64{10, 10}));
    ASSERT_EQ(edges.derivedFrom.size(), 1u);
    EXPECT_TRUE(edges.derivedFrom[0].first == ObjectId::fromAnchor(kDerivedLayer, Point64{10, 80}));
    EXPECT_TRUE(edges.derivedFrom[0].second == ObjectId::fromAnchor(kRawLayer, Point64{10, 10}));
}

// A Contains producer's object that arrives through the seam merger is admitted
// by its tag as a whole one is: the restriction holds the nucleus's anchor, not
// the cell's own, and the cell is kept. A DerivedFrom producer's merged object
// is still judged by its own anchor.
TEST(Provenance, TagAdmissionCoversSeamMergedObjects) {
    ts::registerTestOperations();
    const std::shared_ptr<slideio::Scene> scene =
        ts::makeSyntheticScene({{64, 128, 0, 0}}, {slideio::DataType::DT_Byte}, lowerRun);
    ZeroSource raw;
    const int64_t tag = detail::packAnchor(Point64{10, 80});
    const Rect64 lowerHalf{0, 64, 64, 64};
    for (const bool seams : {false, true}) {
        SCOPED_TRACE(seams ? "through the merger" : "whole");
        PipelineSpec spec = taggingSpec(tag, 1, false, "Contains", -70, seams);
        spec.restrictTo(lowerHalf);
        CountingEdgeSink edges;
        Pipeline p(scene, config(64), spec);
        p.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer).edgeSink(&edges);
        ts::CollectingObjectSink sink;
        p.runInto(sink, nullptr, CancellationToken());
        ASSERT_EQ(sink.emittedCount(), 1);
        EXPECT_TRUE(sink.records()[0].geometry().anchor() == (Point64{10, 10}));
        EXPECT_EQ(detail::PipelineAccess::impl(p).counters.droppedByRestriction.load(), 0);
        ASSERT_EQ(edges.parents.size(), 1u);
        EXPECT_TRUE(edges.parents[0].first == ObjectId::fromAnchor(kRawLayer, Point64{10, 80}));
        EXPECT_TRUE(edges.parents[0].second == ObjectId::fromAnchor(kLayer, Point64{10, 10}));
    }

    PipelineSpec spec = taggingSpec(tag, 1, false, "DerivedFrom", -70, true);
    spec.restrictTo(lowerHalf);
    Pipeline derived(scene, config(64), spec);
    derived.bindLayer("objects", kLayer).auxiliaryRaster("raw", &raw, kRawLayer);
    ts::CollectingObjectSink derivedSink;
    derived.runInto(derivedSink, nullptr, CancellationToken());
    EXPECT_EQ(derivedSink.emittedCount(), 0);
    EXPECT_EQ(detail::PipelineAccess::impl(derived).counters.droppedByRestriction.load(), 1);
}

TEST(Provenance, UnboundProvenanceBindingIsRefusedAtValidate) {
    const std::shared_ptr<slideio::Scene> scene = runScene();
    ZeroSource raw;
    for (const bool boundWithoutLayer : {false, true}) {
        SCOPED_TRACE(boundWithoutLayer ? "bound without a layer" : "not bound");
        // With an edge sink the run would assert edges to the binding's layer: refused.
        CountingEdgeSink edges;
        Pipeline p(scene, config(256), taggingSpec(5, -1));
        p.bindLayer("objects", kLayer).edgeSink(&edges);
        if (boundWithoutLayer) {
            p.auxiliaryRaster("raw", &raw);
        }
        try {
            p.validate();
            FAIL() << "validate() accepted an unbound provenance binding";
        } catch (const InvalidArgumentError& e) {
            const std::string message = e.what();
            EXPECT_NE(message.find("test.tagging"), std::string::npos) << message;
            EXPECT_NE(message.find("\"raw\""), std::string::npos) << message;
        }
        // Without one nothing is asserted or checked: the tags are ignored.
        Pipeline unchecked(scene, config(256), taggingSpec(5, -1));
        unchecked.bindLayer("objects", kLayer);
        if (boundWithoutLayer) {
            unchecked.auxiliaryRaster("raw", &raw);
        }
        EXPECT_NO_THROW(unchecked.validate());
        ts::CollectingObjectSink sink;
        unchecked.runInto(sink, nullptr, CancellationToken());
        EXPECT_EQ(sink.emittedCount(), 4);
        EXPECT_EQ(unchecked.provenanceEdgeCount(), 0);
        // Binding a sink afterwards makes the next validate() refuse.
        unchecked.edgeSink(&edges);
        EXPECT_THROW(unchecked.validate(), InvalidArgumentError);
        // A NoEdge producer asserts nothing, so even with a sink it needs no layer.
        CountingEdgeSink noEdges;
        Pipeline noEdge(scene, config(256), taggingSpec(5, -1, false, "NoEdge"));
        noEdge.bindLayer("objects", kLayer).edgeSink(&noEdges);
        if (boundWithoutLayer) {
            noEdge.auxiliaryRaster("raw", &raw);
        }
        EXPECT_NO_THROW(noEdge.validate());
        ts::CollectingObjectSink noEdgeSink;
        noEdge.runInto(noEdgeSink, nullptr, CancellationToken());
        EXPECT_EQ(noEdgeSink.emittedCount(), 4);
        EXPECT_TRUE(noEdges.derivedFrom.empty());
        EXPECT_TRUE(noEdges.parents.empty());
    }
    // A producer naming no binding needs none.
    Pipeline untraced(scene, config(256), taggingSpec(5, -1, true));
    untraced.bindLayer("objects", kLayer);
    EXPECT_NO_THROW(untraced.validate());
}
