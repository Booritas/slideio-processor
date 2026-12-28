// Requirements: UR-RES-22
#include "storage/helper_process.hpp"
#include "storage/store_fixture.hpp"

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/storage/aggregate_query.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace slideio::processor;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

AggregateQuery valid() {
    AggregateQuery query;
    query.selection(ObjectQuery().layer(LayerId(1)));
    return query;
}

// validate() throws InvalidArgumentError whose text starts "AggregateQuery: " and
// holds `part`.
void expectRefusal(const AggregateQuery& query, const char* part) {
    try {
        query.validate();
        ADD_FAILURE() << "not refused: " << part;
    } catch (const InvalidArgumentError& error) {
        const std::string what = error.what();
        EXPECT_NE(what.find("AggregateQuery: "), std::string::npos) << what;
        EXPECT_NE(what.find(part), std::string::npos) << what;
    }
}

AggregateQuery withEdges(const std::vector<double>& edges) {
    AggregateQuery query = valid();
    query.measurement("score").histogram(edges.data(), static_cast<int32_t>(edges.size()));
    return query;
}

Polygon square() {
    const Point64 ring[] = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    Polygon polygon;
    polygon.addRing(ring, 4, false);
    return polygon;
}

constexpr int kCells = 9;

// Nine 10 x 10 cells in a row by the Complete stage `seg`: cell i is anchored at (20 i, 0),
// has score (i + 1) / 10 and area 100; cells 0-2 are labelled positive, 3-4 negative and
// the rest not at all.
class AggregateTest : public StoreFixture {
protected:
    void SetUp() override {
        StoreFixture::SetUp();
        cells = store().layers().declareSemantic("cells", store().layers().pixelLayer());
        nuclei = store().layers().declareSemantic("nuclei", cells);
        positive = store().vocabulary().addLocal("ki67 positive");
        negative = store().vocabulary().addLocal("ki67 negative");
        seg = declare("seg");
        ObjectWriterPtr w = store().objects().writerForStage(seg);
        for (int i = 0; i < kCells; ++i) {
            ObjectRecord record = recordAt(cells, i * 20, 0, 10);
            record.measurements().set("score", (i + 1) / 10.0, MeasurementUnit::Dimensionless);
            record.measurements().set("area", 100.0, MeasurementUnit::SquarePixels);
            if (i < 5) record.setLabel(i < 3 ? positive : negative);
            w->emit(record);
        }
        w->flush();
        setStatus(seg, StageStatus::Complete);
    }

    StageId declare(const char* name) { return store().stageStateWriter().declare(name, ""); }
    void setStatus(StageId stage, StageStatus status) { store().stageStateWriter().setStatus(stage, status); }

    static ObjectRecord recordAt(LayerId layer, int64_t x, int64_t y, int64_t side) {
        const Point64 ring[] = {{x, y}, {x + side, y}, {x + side, y + side}, {x, y + side}};
        Polygon polygon;
        polygon.addRing(ring, 4, false);
        ObjectRecord record;
        record.setLayer(layer);
        record.setGeometry(polygon);
        return record;
    }
    ObjectId cell(int i) const { return ObjectId::fromAnchor(cells, Point64{i * 20, 0}); }

    // Asserts `name` = `value` on cells [0, count) by `stage`, and completes the stage.
    void assertAndComplete(StageId stage, const char* name, double value, int count) {
        AnnotationWriterPtr w = store().annotations().writerForStage(stage);
        for (int i = 0; i < count; ++i) w->assertMeasurement(cell(i), name, value, MeasurementUnit::Dimensionless);
        w->flush();
        setStatus(stage, StageStatus::Complete);
    }
    void assertRunning(StageId stage, const char* name, double value, int count) {
        setStatus(stage, StageStatus::Running);
        AnnotationWriterPtr w = store().annotations().writerForStage(stage);
        for (int i = 0; i < count; ++i) w->assertMeasurement(cell(i), name, value, MeasurementUnit::Dimensionless);
        w->flush();
    }

    // Writes one `side` x `side` nucleus with the area of its square at each anchor, by `seg`.
    void addNuclei(const std::vector<Point64>& anchors, int64_t side = 5) {
        ObjectWriterPtr w = store().objects().writerForStage(seg);
        for (const Point64& anchor : anchors) {
            ObjectRecord record = recordAt(nuclei, anchor.x, anchor.y, side);
            record.measurements().set("area", static_cast<double>(side * side), MeasurementUnit::SquarePixels);
            w->emit(record);
        }
        w->flush();
    }
    // Writes the square region [x, x + side) x [y, y + side) into the layer "regions", by a
    // Complete stage and without measurements, as an imported region has none.
    ObjectId addRegion(int64_t x, int64_t y, int64_t side, LabelId label = LabelId()) {
        if (!regions.isValid()) {
            regions = store().layers().declareSemantic("regions", store().layers().pixelLayer());
            regionStage = declare("regions");
            setStatus(regionStage, StageStatus::Complete);
        }
        ObjectRecord record = recordAt(regions, x, y, side);
        if (label.isValid()) record.setLabel(label);
        ObjectWriterPtr w = store().objects().writerForStage(regionStage);
        w->emit(record);
        w->flush();
        return ObjectId::fromAnchor(regions, Point64{x, y});
    }
    AggregateQuery nucleiByRegion(const ObjectQuery& filter = ObjectQuery()) const {
        AggregateQuery query;
        query.selection(ObjectQuery().layer(nuclei)).groupByRegionsOf(regions, filter);
        return query;
    }

    AggregateQuery overCells(const char* measurement = "score") const {
        AggregateQuery query;
        query.selection(ObjectQuery().layer(cells)).measurement(measurement);
        return query;
    }
    // The only group of `query`'s result.
    AggregateGroup single(const AggregateQuery& query) {
        const AggregateResult result = aggregate(store(), query);
        EXPECT_EQ(result.groupCount(), 1);
        return result.groupAt(0);
    }

    LayerId cells;
    LayerId nuclei;
    LabelId positive;
    LabelId negative;
    StageId seg;
    LayerId regions;      // valid once addRegion() ran
    StageId regionStage;
};

void expectUnmeasured(const AggregateGroup& group) {
    EXPECT_EQ(group.measured(), 0);
    EXPECT_EQ(group.sum(), 0.0);
    EXPECT_TRUE(std::isnan(group.mean()));
    EXPECT_TRUE(std::isnan(group.stdDev()));
    EXPECT_TRUE(std::isnan(group.min()));
    EXPECT_TRUE(std::isnan(group.max()));
}

// aggregate() throws InvalidArgumentError whose text starts "aggregate: " and holds `part`.
void expectStoreRefusal(Store& store, const AggregateQuery& query, const char* part) {
    try {
        aggregate(store, query);
        ADD_FAILURE() << "not refused: " << part;
    } catch (const InvalidArgumentError& error) {
        const std::string what = error.what();
        EXPECT_EQ(what.rfind("aggregate: ", 0), 0u) << what;
        EXPECT_NE(what.find(part), std::string::npos) << what;
    }
}

// The whole JSON text of a result.
std::string jsonOf(const AggregateResult& result) {
    std::string text(static_cast<size_t>(result.toJson(nullptr, 0)) + 1, '\0');
    result.toJson(text.data(), static_cast<int32_t>(text.size()));
    text.pop_back();
    return text;
}

} // namespace

TEST(AggregateQuery, SettersRoundTrip) {
    AggregateQuery query;
    EXPECT_FALSE(query.hasSelection());
    EXPECT_TRUE(query.selectionValue().isUnfiltered());
    EXPECT_STREQ(query.measurementName(), "");
    EXPECT_TRUE(query.hasStatistic(Statistic::Count));
    EXPECT_FALSE(query.hasStatistic(Statistic::Mean));
    EXPECT_EQ(query.percentileCount(), 0);
    EXPECT_EQ(query.histogramEdgeCount(), 0);
    EXPECT_EQ(query.groupBy(), GroupBy::None);
    EXPECT_FALSE(query.groupStage().isValid());
    EXPECT_FALSE(query.groupLayer().isValid());
    EXPECT_TRUE(query.regionsValue().isUnfiltered());
    EXPECT_TRUE(query.includesUngrouped());
    EXPECT_FALSE(query.hasPixelSize());
    EXPECT_EQ(query.pixelSizeValue(), 0.0);

    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery& returned = query.selection(ObjectQuery().layer(LayerId(3)))
                                   .measurement("score")
                                   .statistic(Statistic::Mean)
                                   .statistic(Statistic::Density)
                                   .percentile(50)
                                   .percentile(0)
                                   .histogram(edges, 3)
                                   .includeUngrouped(false)
                                   .pixelSizeMicrometres(0.5);
    EXPECT_EQ(&returned, &query);
    EXPECT_TRUE(query.hasSelection());
    EXPECT_EQ(query.selectionValue().layerValue(), LayerId(3));
    EXPECT_STREQ(query.measurementName(), "score");
    EXPECT_TRUE(query.hasStatistic(Statistic::Count));
    EXPECT_TRUE(query.hasStatistic(Statistic::Mean));
    EXPECT_TRUE(query.hasStatistic(Statistic::Density));
    EXPECT_TRUE(query.hasStatistic(Statistic::Percentile));
    EXPECT_TRUE(query.hasStatistic(Statistic::Histogram));
    EXPECT_FALSE(query.hasStatistic(Statistic::Sum));
    ASSERT_EQ(query.percentileCount(), 2);
    EXPECT_EQ(query.percentileAt(0), 50.0);
    EXPECT_EQ(query.percentileAt(1), 0.0);
    ASSERT_EQ(query.histogramEdgeCount(), 3);
    EXPECT_EQ(query.histogramEdgeAt(0), 0.25);
    EXPECT_EQ(query.histogramEdgeAt(2), 0.85);
    EXPECT_FALSE(query.includesUngrouped());
    EXPECT_TRUE(query.hasPixelSize());
    EXPECT_EQ(query.pixelSizeValue(), 0.5);
    EXPECT_NO_THROW(query.validate());

    EXPECT_THROW(query.percentileAt(-1), InvalidArgumentError);
    EXPECT_THROW(query.percentileAt(2), InvalidArgumentError);
    EXPECT_THROW(query.histogramEdgeAt(-1), InvalidArgumentError);
    EXPECT_THROW(query.histogramEdgeAt(3), InvalidArgumentError);

    query.measurement(nullptr);
    EXPECT_STREQ(query.measurementName(), "");
}

TEST(AggregateQuery, RefusalsNameTheField) {
    EXPECT_NO_THROW(valid().validate());
    expectRefusal(AggregateQuery(), "no selection");

    const std::pair<Statistic, const char*> needMeasurement[] = {
        {Statistic::Sum, "Sum"},           {Statistic::Mean, "Mean"},
        {Statistic::StdDev, "StdDev"},     {Statistic::Min, "Min"},
        {Statistic::Max, "Max"},           {Statistic::Percentile, "Percentile"},
        {Statistic::Histogram, "Histogram"}};
    for (const auto& [statistic, name] : needMeasurement) {
        const std::string part = std::string("statistic ") + name + " needs a measurement";
        expectRefusal(valid().statistic(statistic), part.c_str());
    }
    EXPECT_NO_THROW(valid()
                        .statistic(Statistic::Count)
                        .statistic(Statistic::Density)
                        .statistic(Statistic::AreaFraction)
                        .validate());
    expectRefusal(valid().statistic(static_cast<Statistic>(99)), "unknown statistic");

    for (double p : {-0.5, 100.5, kNaN, kInfinity}) {
        expectRefusal(valid().measurement("score").percentile(p), "percentile");
    }
    EXPECT_NO_THROW(valid().measurement("score").percentile(0).percentile(100).validate());

    expectRefusal(valid().measurement("score").statistic(Statistic::Percentile),
                  "statistic Percentile needs at least one percentile");
    EXPECT_NO_THROW(
        valid().measurement("score").statistic(Statistic::Percentile).percentile(50).validate());

    expectRefusal(withEdges({}), "statistic Histogram needs histogram edges");
    expectRefusal(withEdges({1.0}), "histogram needs at least 2 edges");
    expectRefusal(valid().measurement("score").statistic(Statistic::Histogram),
                  "statistic Histogram needs histogram edges");
    expectRefusal(valid().measurement("score").histogram(nullptr, 3),
                  "statistic Histogram needs histogram edges");
    expectRefusal(withEdges({1.0, 1.0}), "histogram edges must be strictly ascending");
    expectRefusal(withEdges({2.0, 1.0}), "histogram edges must be strictly ascending");
    expectRefusal(withEdges({0.0, kNaN}), "histogram edges must be finite");
    expectRefusal(withEdges({0.0, kInfinity}), "histogram edges must be finite");
    std::vector<double> edges(1025);
    for (size_t i = 0; i < edges.size(); ++i) {
        edges[i] = static_cast<double>(i);
    }
    expectRefusal(withEdges(edges), "histogram has more than 1024 edges");
    edges.pop_back();
    EXPECT_NO_THROW(withEdges(edges).validate());

    expectRefusal(valid().selection(ObjectQuery().limit(5)),
                  "the selection has a limit, which an aggregate cannot honour");

    const ObjectQuery within =
        ObjectQuery().withinPolygon(square(), SpatialPredicate::Intersects);
    expectRefusal(valid().selection(within).groupByRegionsOf(LayerId(2)),
                  "RegionsOf and a selection polygon cannot be combined; filter the regions "
                  "through the regions argument");
    EXPECT_NO_THROW(valid().selection(within).validate());

    for (double size : {0.0, -1.0, kNaN, kInfinity}) {
        expectRefusal(valid().pixelSizeMicrometres(size), "pixelSizeMicrometres");
    }

    expectRefusal(valid().groupByRegionsOf(LayerId(2), ObjectQuery().layer(LayerId(3))),
                  "the regions query names another layer");
    EXPECT_NO_THROW(
        valid().groupByRegionsOf(LayerId(2), ObjectQuery().layer(LayerId(2))).validate());
    EXPECT_NO_THROW(valid().groupByRegionsOf(LayerId(2)).validate());
}

TEST(AggregateQuery, CopyIsIndependent) {
    const double edges[] = {0.0, 1.0};
    AggregateQuery original = valid();
    original.measurement("score").percentile(10).histogram(edges, 2).pixelSizeMicrometres(2.0);

    AggregateQuery copy(original);
    AggregateQuery assigned;
    assigned = original;
    original.measurement("other").percentile(20).pixelSizeMicrometres(3.0);

    for (const AggregateQuery* query : {&copy, &assigned}) {
        EXPECT_STREQ(query->measurementName(), "score");
        EXPECT_EQ(query->percentileCount(), 1);
        EXPECT_EQ(query->histogramEdgeCount(), 2);
        EXPECT_EQ(query->pixelSizeValue(), 2.0);
        EXPECT_EQ(query->selectionValue().layerValue(), LayerId(1));
    }

    AggregateQuery moved(std::move(copy));
    EXPECT_STREQ(moved.measurementName(), "score");
    EXPECT_FALSE(copy.hasSelection());
    EXPECT_STREQ(copy.measurementName(), "");
    copy.measurement("again");
    EXPECT_STREQ(copy.measurementName(), "again");

    assigned = std::move(moved);
    EXPECT_STREQ(assigned.measurementName(), "score");
    EXPECT_FALSE(moved.hasSelection());
}

TEST(AggregateQuery, SecondGroupByReplacesTheFirst) {
    AggregateQuery query = valid();
    query.groupByProducerLabel();
    EXPECT_EQ(query.groupBy(), GroupBy::ProducerLabel);
    query.groupByLabelsOf(StageId(4));
    EXPECT_EQ(query.groupBy(), GroupBy::LabelsOfStage);
    EXPECT_EQ(query.groupStage(), StageId(4));
    query.groupByRegionsOf(LayerId(2), ObjectQuery().label(LabelId(7)));
    EXPECT_EQ(query.groupBy(), GroupBy::RegionsOf);
    EXPECT_FALSE(query.groupStage().isValid());
    EXPECT_EQ(query.groupLayer(), LayerId(2));
    EXPECT_EQ(query.regionsValue().labelValue(), LabelId(7));
    query.groupByParent();
    EXPECT_EQ(query.groupBy(), GroupBy::Parent);
    EXPECT_FALSE(query.groupLayer().isValid());
    EXPECT_TRUE(query.regionsValue().isUnfiltered());
}

TEST(AggregateQuery, AssertedBySetterRoundTrips) {
    AggregateQuery query;
    EXPECT_FALSE(query.hasAssertedBy());
    query.assertedBy(StageId(3));
    EXPECT_TRUE(query.hasAssertedBy());
    EXPECT_EQ(query.assertedByValue(), StageId(3));
    const AggregateQuery copy(query);
    query.assertedBy(StageId());  // an invalid id clears it
    EXPECT_FALSE(query.hasAssertedBy());
    EXPECT_FALSE(query.assertedByValue().isValid());
    EXPECT_TRUE(copy.hasAssertedBy());
    EXPECT_EQ(copy.assertedByValue(), StageId(3));
}

TEST(AggregateQuery, AssertedByWithoutAMeasurementIsRefused) {
    AggregateQuery query = valid();
    query.assertedBy(StageId(3));
    expectRefusal(query, "AggregateQuery: assertedBy needs a measurement");
    query.measurement("score");
    EXPECT_NO_THROW(query.validate());
}

TEST(AggregateQuery, DefaultGroupAndResultAreEmpty) {
    const AggregateGroup group;
    EXPECT_EQ(group.kind(), GroupBy::None);
    EXPECT_FALSE(group.label().isValid());
    EXPECT_STREQ(group.labelName(), "");
    EXPECT_FALSE(group.object().isValid());
    EXPECT_EQ(group.count(), 0);
    EXPECT_EQ(group.measured(), 0);
    EXPECT_EQ(group.sum(), 0.0);
    EXPECT_TRUE(std::isnan(group.mean()));
    EXPECT_TRUE(std::isnan(group.stdDev()));
    EXPECT_TRUE(std::isnan(group.min()));
    EXPECT_TRUE(std::isnan(group.max()));
    EXPECT_EQ(group.percentileCount(), 0);
    EXPECT_EQ(group.binCount(), 0);
    EXPECT_EQ(group.belowFirstEdge(), 0);
    EXPECT_EQ(group.aboveLastEdge(), 0);
    EXPECT_TRUE(std::isnan(group.areaSquareMicrometres()));
    EXPECT_TRUE(std::isnan(group.densityPerSquareMillimetre()));
    EXPECT_TRUE(std::isnan(group.areaFraction()));
    EXPECT_THROW(group.percentileAt(0), InvalidArgumentError);
    EXPECT_THROW(group.binAt(0), InvalidArgumentError);

    AggregateGroup copy = group;
    AggregateGroup moved = std::move(copy);
    EXPECT_STREQ(copy.labelName(), "");
    EXPECT_EQ(moved.count(), 0);

    const AggregateResult result;
    EXPECT_EQ(result.groupCount(), 0);
    EXPECT_THROW(result.groupAt(0), InvalidArgumentError);
    AggregateResult resultCopy = result;
    AggregateResult resultMoved = std::move(resultCopy);
    EXPECT_EQ(resultCopy.groupCount(), 0);
    EXPECT_EQ(resultMoved.groupCount(), 0);
}

TEST_F(AggregateTest, EveryStatisticAgainstHandValues) {
    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery query = overCells();
    query.statistic(Statistic::Sum)
        .statistic(Statistic::Mean)
        .statistic(Statistic::StdDev)
        .statistic(Statistic::Min)
        .statistic(Statistic::Max)
        .percentile(0)
        .percentile(50)
        .percentile(100)
        .histogram(edges, 3);
    const AggregateGroup all = single(query);
    EXPECT_EQ(all.kind(), GroupBy::None);
    EXPECT_FALSE(all.label().isValid());
    EXPECT_STREQ(all.labelName(), "");
    EXPECT_FALSE(all.object().isValid());
    EXPECT_EQ(all.count(), 9);
    EXPECT_EQ(all.measured(), 9);
    EXPECT_DOUBLE_EQ(all.sum(), 4.5);
    EXPECT_DOUBLE_EQ(all.mean(), 0.5);
    EXPECT_NEAR(all.stdDev(), std::sqrt(0.6 / 9), 1e-12);  // squared deviations: 2 (.16 + .09 + .04 + .01)
    EXPECT_EQ(all.min(), 0.1);
    EXPECT_EQ(all.max(), 0.9);
    ASSERT_EQ(all.percentileCount(), 3);
    EXPECT_EQ(all.percentileAt(0), 0.1);
    EXPECT_EQ(all.percentileAt(1), 0.5);  // odd n: the 5th of 9
    EXPECT_EQ(all.percentileAt(2), 0.9);
    ASSERT_EQ(all.binCount(), 2);
    EXPECT_EQ(all.binAt(0), 3);
    EXPECT_EQ(all.binAt(1), 3);
    EXPECT_EQ(all.belowFirstEdge(), 2);
    EXPECT_EQ(all.aboveLastEdge(), 1);
    // No region and no selection polygon: no area.
    EXPECT_TRUE(std::isnan(all.areaSquareMicrometres()));
    EXPECT_TRUE(std::isnan(all.densityPerSquareMillimetre()));
    EXPECT_TRUE(std::isnan(all.areaFraction()));

    query.selection(ObjectQuery().layer(cells).measurementAtMost("score", 0.85));
    const AggregateGroup eight = single(query);
    EXPECT_EQ(eight.count(), 8);
    EXPECT_EQ(eight.percentileAt(1), 0.4);  // even n: the 4th of 8

    // An empty selection is still one group.
    query.selection(ObjectQuery().layer(nuclei));
    const AggregateGroup none = single(query);
    EXPECT_EQ(none.count(), 0);
    expectUnmeasured(none);
}

TEST_F(AggregateTest, NearestRankIsExactForWholeRanks) {
    // 100 values 1..100: percentile p is p itself; p / 100 * 100 in double overshoots 7.
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    for (int i = 1; i <= 100; ++i) {
        ObjectRecord record = recordAt(nuclei, i * 20, 100, 10);
        record.measurements().set("rank", i, MeasurementUnit::Dimensionless);
        w->emit(record);
    }
    w->flush();
    AggregateQuery query;
    query.selection(ObjectQuery().layer(nuclei)).measurement("rank");
    for (int p = 1; p <= 100; ++p) query.percentile(p);
    const AggregateGroup group = single(query);
    for (int p = 1; p <= 100; ++p) EXPECT_EQ(group.percentileAt(p - 1), p);
}

TEST_F(AggregateTest, NearestRankIsExactForFractionalPercentiles) {
    // 1000 values 1..1000: percentile p is 10 p when that is whole; 16.1 * 1000 / 100 in double
    // overshoots 161.
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    for (int i = 1; i <= 1000; ++i) {
        ObjectRecord record = recordAt(nuclei, i * 20, 100, 10);
        record.measurements().set("rank", i, MeasurementUnit::Dimensionless);
        w->emit(record);
    }
    w->flush();
    AggregateQuery query;
    query.selection(ObjectQuery().layer(nuclei)).measurement("rank");
    for (int tenth = 1; tenth <= 1000; ++tenth) query.percentile(tenth / 10.0);
    query.percentile(16.11).percentile(16.1000001);  // between two ranks: the upper one
    const AggregateGroup group = single(query);
    EXPECT_EQ(group.percentileAt(160), 161);  // p = 16.1
    for (int tenth = 1; tenth <= 1000; ++tenth) EXPECT_EQ(group.percentileAt(tenth - 1), tenth);
    EXPECT_EQ(group.percentileAt(1000), 162);
    EXPECT_EQ(group.percentileAt(1001), 162);
}

TEST_F(AggregateTest, MeasuredCountsOnlyObjectsWithTheValue) {
    const double edges[] = {0.0, 1.0};
    AggregateQuery query = overCells("missing");
    query.statistic(Statistic::Mean).percentile(50).histogram(edges, 2);
    const AggregateGroup missing = single(query);
    EXPECT_EQ(missing.count(), 9);
    expectUnmeasured(missing);
    ASSERT_EQ(missing.percentileCount(), 1);
    EXPECT_TRUE(std::isnan(missing.percentileAt(0)));
    ASSERT_EQ(missing.binCount(), 1);
    EXPECT_EQ(missing.binAt(0), 0);

    // Some objects have it: the others count, but add no value.
    assertAndComplete(declare("partial"), "partial", 4.0, 2);
    const AggregateGroup partial = single(overCells("partial"));
    EXPECT_EQ(partial.count(), 9);
    EXPECT_EQ(partial.measured(), 2);
    EXPECT_EQ(partial.mean(), 4.0);

    // Without a measurement only the count is defined.
    AggregateQuery countOnly;
    countOnly.selection(ObjectQuery().layer(cells));
    const AggregateGroup counted = single(countOnly);
    EXPECT_EQ(counted.count(), 9);
    expectUnmeasured(counted);
}

TEST_F(AggregateTest, AssertedValueIsUsedWhenTheProducerHasNone) {
    const StageId rule = declare("rule");
    assertAndComplete(rule, "class", 2.0, kCells);
    const AggregateGroup classes = single(overCells("class"));
    EXPECT_EQ(classes.count(), 9);
    EXPECT_EQ(classes.measured(), 9);
    EXPECT_EQ(classes.sum(), 18.0);

    // The producer's own value wins over an assertion of the same name.
    assertAndComplete(rule, "score", 100.0, kCells);
    EXPECT_EQ(single(overCells()).max(), 0.9);
}

TEST_F(AggregateTest, AssertedValueComesFromTheLatestCompletedStage) {
    // The stage that completes last has the smaller id, so the id cannot decide.
    const StageId late = declare("late");
    const StageId early = declare("early");
    assertAndComplete(early, "class", 1.0, kCells);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assertAndComplete(late, "class", 2.0, 3);
    ASSERT_LT(store().stageStates().completedAtUnixMs(early), store().stageStates().completedAtUnixMs(late));

    const AggregateGroup both = single(overCells("class"));
    EXPECT_EQ(both.measured(), 9);
    EXPECT_EQ(both.sum(), 12.0);  // 6 x 1 + 3 x 2

    setStatus(late, StageStatus::Running);
    EXPECT_EQ(single(overCells("class")).sum(), 9.0);
    AggregateQuery inFlight = overCells("class");
    inFlight.selection(ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    EXPECT_EQ(single(inFlight).sum(), 12.0);
}

TEST_F(AggregateTest, RunningStageOutranksEveryCompletedOneUnderIncludeInFlight) {
    // A stage that never completed keeps completion time 0; it must not rank below the
    // completed stage it is superseding when the observer opted into in-flight work.
    const StageId completed = declare("completed");
    const StageId running = declare("running");
    assertAndComplete(completed, "class", 1.0, kCells);
    assertRunning(running, "class", 2.0, 3);
    ASSERT_EQ(store().stageStates().completedAtUnixMs(running), 0);

    EXPECT_EQ(single(overCells("class")).sum(), 9.0);  // CompletedOnly: the running stage is invisible
    AggregateQuery inFlight = overCells("class");
    inFlight.selection(ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    EXPECT_EQ(single(inFlight).sum(), 12.0);  // 6 x 1 + 3 x 2

    // Once it completes it is the latest completed stage and wins under either view.
    setStatus(running, StageStatus::Complete);
    EXPECT_EQ(single(overCells("class")).sum(), 12.0);
    EXPECT_EQ(single(inFlight).sum(), 12.0);
}

TEST_F(AggregateTest, AssertedByReadsOneStagesValueOnly) {
    const StageId a = declare("a");
    const StageId b = declare("b");
    assertAndComplete(a, "score", 100.0, 3);
    assertAndComplete(b, "score", 7.0, kCells);

    AggregateQuery query = overCells();
    query.statistic(Statistic::Sum).assertedBy(a);
    AggregateGroup group = single(query);
    EXPECT_EQ(group.count(), kCells);
    EXPECT_EQ(group.measured(), 3);  // the producer's scores are ignored
    EXPECT_EQ(group.sum(), 300.0);

    query.assertedBy(b);  // though `a` completed before it
    group = single(query);
    EXPECT_EQ(group.measured(), kCells);
    EXPECT_EQ(group.sum(), 63.0);

    EXPECT_DOUBLE_EQ(single(overCells()).sum(), 4.5);  // without assertedBy, the producer's
}

TEST_F(AggregateTest, AssertedByFollowsTheSelectionsVisibility) {
    const StageId a = declare("a");
    assertRunning(a, "score", 100.0, 3);
    AggregateQuery query = overCells();
    query.assertedBy(a);
    const AggregateGroup completedOnly = single(query);
    EXPECT_EQ(completedOnly.count(), kCells);
    expectUnmeasured(completedOnly);

    query.selection(ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    const AggregateGroup inFlight = single(query);
    EXPECT_EQ(inFlight.measured(), 3);
    EXPECT_EQ(inFlight.sum(), 300.0);
}

TEST_F(AggregateTest, AssertedByAnUndeclaredStageIsRefused) {
    AggregateQuery query = overCells();
    query.assertedBy(StageId(999));
    expectStoreRefusal(store(), query, "aggregate: stage 999 is not declared");
}

TEST_F(AggregateTest, AssertedByAppearsInTheJson) {
    const StageId a = declare("a");
    assertAndComplete(a, "score", 100.0, 3);
    AggregateQuery query = overCells();
    query.assertedBy(a);
    const std::string json = jsonOf(aggregate(store(), query));
    const std::string expected = "\"measurement\":\"score\",\"assertedBy\":" + std::to_string(a.value());
    EXPECT_NE(json.find(expected), std::string::npos) << json;
}

TEST_F(AggregateTest, LargerStageIdBreaksACompletionTie) {
    const StageId smaller = declare("smaller");
    const StageId larger = declare("larger");
    ASSERT_LT(smaller, larger);
    assertAndComplete(larger, "class", 2.0, kCells);
    assertAndComplete(smaller, "class", 1.0, kCells);
    ASSERT_EQ(execInAnotherProcess(pathUtf8(), "UPDATE stages SET completed_at_ms = 1000"), 0);
    ASSERT_EQ(store().stageStates().completedAtUnixMs(smaller), store().stageStates().completedAtUnixMs(larger));
    EXPECT_EQ(single(overCells("class")).sum(), 18.0);
}

TEST_F(AggregateTest, DeviationIsExactAroundALargeMean) {
    // Integrated intensities run to 1e9 and beyond; sumsq / n - mean^2 cancels to noise there.
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    for (int i = 1; i <= 3; ++i) {
        ObjectRecord record = recordAt(nuclei, i * 20, 100, 10);
        record.measurements().set("integrated", 1e9 + i, MeasurementUnit::Intensity);
        w->emit(record);
    }
    w->flush();
    AggregateQuery query;
    query.selection(ObjectQuery().layer(nuclei)).measurement("integrated").statistic(Statistic::StdDev);
    const AggregateGroup group = single(query);
    EXPECT_EQ(group.measured(), 3);
    EXPECT_DOUBLE_EQ(group.mean(), 1e9 + 2);
    EXPECT_NEAR(group.stdDev(), std::sqrt(2.0 / 3.0), 1e-9);  // the population deviation of 1, 2, 3
}

TEST_F(AggregateTest, NonFiniteVarianceGivesNaNDeviation) {
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    const std::pair<const char*, double> values[] = {
        {"unbounded", 1.0}, {"unbounded", kInfinity}, {"huge", 1e200}, {"huge", 3e200},  // huge squares overflow
        {"vast", 1e308},    {"vast", 1e308}};                                           // the vast sum does
    int x = 0;
    for (const auto& [name, value] : values) {
        ObjectRecord record = recordAt(nuclei, x += 20, 100, 10);
        record.measurements().set(name, value, MeasurementUnit::Dimensionless);
        w->emit(record);
    }
    w->flush();
    AggregateQuery query;
    query.selection(ObjectQuery().layer(nuclei)).measurement("unbounded");
    const AggregateGroup unbounded = single(query);
    EXPECT_EQ(unbounded.measured(), 2);
    EXPECT_EQ(unbounded.min(), 1.0);
    EXPECT_EQ(unbounded.max(), kInfinity);
    EXPECT_EQ(unbounded.mean(), kInfinity);
    EXPECT_TRUE(std::isnan(unbounded.stdDev()));
    const AggregateGroup huge = single(query.measurement("huge"));
    EXPECT_DOUBLE_EQ(huge.mean(), 2e200);
    EXPECT_TRUE(std::isnan(huge.stdDev()));
    const AggregateGroup vast = single(query.measurement("vast"));
    EXPECT_EQ(vast.mean(), kInfinity);
    EXPECT_TRUE(std::isnan(vast.stdDev()));  // not 0, beside a mean that is not a number
}

TEST_F(AggregateTest, ProducerLabelGroupsAndUngrouped) {
    AggregateQuery query = overCells();
    query.groupByProducerLabel().statistic(Statistic::Mean).percentile(100);
    const AggregateResult result = aggregate(store(), query);
    ASSERT_EQ(result.groupCount(), 3);  // by label id, the ungrouped last
    const AggregateGroup& first = result.groupAt(0);
    EXPECT_EQ(first.kind(), GroupBy::ProducerLabel);
    EXPECT_EQ(first.label(), positive);
    EXPECT_STREQ(first.labelName(), "ki67 positive");
    EXPECT_FALSE(first.object().isValid());
    EXPECT_EQ(first.count(), 3);
    EXPECT_DOUBLE_EQ(first.mean(), 0.2);
    EXPECT_EQ(first.percentileAt(0), 0.3);
    const AggregateGroup& second = result.groupAt(1);
    EXPECT_EQ(second.label(), negative);
    EXPECT_STREQ(second.labelName(), "ki67 negative");
    EXPECT_EQ(second.count(), 2);
    EXPECT_DOUBLE_EQ(second.mean(), 0.45);
    EXPECT_EQ(second.percentileAt(0), 0.5);
    const AggregateGroup& ungrouped = result.groupAt(2);
    EXPECT_EQ(ungrouped.kind(), GroupBy::ProducerLabel);
    EXPECT_FALSE(ungrouped.label().isValid());
    EXPECT_STREQ(ungrouped.labelName(), "");
    EXPECT_EQ(ungrouped.count(), 4);
    EXPECT_EQ(ungrouped.percentileAt(0), 0.9);

    query.includeUngrouped(false);
    const AggregateResult labelled = aggregate(store(), query);
    ASSERT_EQ(labelled.groupCount(), 2);
    EXPECT_EQ(labelled.groupAt(1).label(), negative);

    // Nothing selected: no group, not an empty ungrouped one.
    query.includeUngrouped(true).selection(ObjectQuery().layer(nuclei));
    EXPECT_EQ(aggregate(store(), query).groupCount(), 0);
}

TEST_F(AggregateTest, LabelsOfStageCountsAnObjectInEveryLabel) {
    const StageId tagger = declare("tagger");
    const StageId other = declare("other");
    {
        AnnotationWriterPtr w = store().annotations().writerForStage(tagger);
        w->assertLabel(cell(0), positive);
        w->assertLabel(cell(0), negative);
        w->assertLabel(cell(8), positive);
        w->flush();
        AnnotationWriterPtr o = store().annotations().writerForStage(other);
        o->assertLabel(cell(7), positive);  // another stage's label groups nothing here
        o->flush();
    }
    setStatus(tagger, StageStatus::Complete);
    setStatus(other, StageStatus::Complete);

    AggregateQuery query = overCells();
    query.groupByLabelsOf(tagger);
    const AggregateResult result = aggregate(store(), query);
    ASSERT_EQ(result.groupCount(), 3);
    EXPECT_EQ(result.groupAt(0).kind(), GroupBy::LabelsOfStage);
    EXPECT_EQ(result.groupAt(0).label(), positive);
    EXPECT_STREQ(result.groupAt(0).labelName(), "ki67 positive");
    EXPECT_EQ(result.groupAt(0).count(), 2);
    EXPECT_DOUBLE_EQ(result.groupAt(0).sum(), 1.0);  // cells 0 and 8
    EXPECT_EQ(result.groupAt(1).label(), negative);
    EXPECT_EQ(result.groupAt(1).count(), 1);
    EXPECT_EQ(result.groupAt(1).sum(), 0.1);
    EXPECT_FALSE(result.groupAt(2).label().isValid());
    EXPECT_EQ(result.groupAt(2).count(), 7);

    // A running stage's labels are not visible by default.
    setStatus(tagger, StageStatus::Running);
    const AggregateResult hidden = aggregate(store(), query);
    ASSERT_EQ(hidden.groupCount(), 1);
    EXPECT_FALSE(hidden.groupAt(0).label().isValid());
    EXPECT_EQ(hidden.groupAt(0).count(), 9);
    query.selection(ObjectQuery().layer(cells).visibility(StageVisibility::IncludeInFlight));
    EXPECT_EQ(aggregate(store(), query).groupCount(), 3);
}

TEST_F(AggregateTest, ParentGroupsKeyByTheParentObjectId) {
    const StageId attach = declare("attach");
    {
        ObjectWriterPtr w = store().objects().writerForStage(attach);
        for (const int x : {162, 165, 2, 300}) {
            ObjectRecord nucleus = recordAt(nuclei, x, 2, 2);
            nucleus.measurements().set("x", x, MeasurementUnit::Dimensionless);
            w->emit(nucleus);
        }
        w->flush();
        EdgeWriterPtr e = store().edges().writerForStage(attach);
        e->assertParent(ObjectId::fromAnchor(nuclei, Point64{162, 2}), cell(8));
        e->assertParent(ObjectId::fromAnchor(nuclei, Point64{165, 2}), cell(8));
        e->assertParent(ObjectId::fromAnchor(nuclei, Point64{2, 2}), cell(0));
        e->flush();
    }
    setStatus(attach, StageStatus::Complete);

    AggregateQuery query;
    query.selection(ObjectQuery().layer(nuclei)).measurement("x").groupByParent();
    const AggregateResult result = aggregate(store(), query);
    ASSERT_EQ(result.groupCount(), 3);  // by the parent's ObjectId, the unattached last
    EXPECT_EQ(result.groupAt(0).kind(), GroupBy::Parent);
    EXPECT_EQ(result.groupAt(0).object(), cell(0));
    EXPECT_FALSE(result.groupAt(0).label().isValid());
    EXPECT_STREQ(result.groupAt(0).labelName(), "");
    EXPECT_EQ(result.groupAt(0).count(), 1);
    EXPECT_EQ(result.groupAt(1).object(), cell(8));
    EXPECT_EQ(result.groupAt(1).count(), 2);
    EXPECT_EQ(result.groupAt(1).sum(), 327.0);
    EXPECT_FALSE(result.groupAt(2).object().isValid());
    EXPECT_EQ(result.groupAt(2).count(), 1);
    EXPECT_EQ(result.groupAt(2).sum(), 300.0);
}

TEST_F(AggregateTest, SingleObjectGroupIsWellDefined) {
    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery query = overCells();
    query.selection(ObjectQuery().layer(cells).measurementAtLeast("score", 0.65).measurementAtMost("score", 0.75))
        .statistic(Statistic::StdDev)
        .percentile(0)
        .percentile(37.5)
        .percentile(100)
        .histogram(edges, 3);
    const AggregateGroup one = single(query);
    EXPECT_EQ(one.count(), 1);
    EXPECT_EQ(one.measured(), 1);
    EXPECT_EQ(one.mean(), 0.7);
    EXPECT_EQ(one.stdDev(), 0.0);
    for (int32_t i = 0; i < 3; ++i) EXPECT_EQ(one.percentileAt(i), 0.7);
    EXPECT_EQ(one.binAt(0), 0);
    EXPECT_EQ(one.binAt(1), 1);
    EXPECT_EQ(one.belowFirstEdge() + one.aboveLastEdge(), 0);
}

TEST_F(AggregateTest, HistogramEdgesAreHalfOpen) {
    {
        ObjectWriterPtr w = store().objects().writerForStage(seg);
        for (const double value : {0.25, 0.85}) {
            ObjectRecord record = recordAt(nuclei, value < 0.5 ? 0 : 20, 100, 10);
            record.measurements().set("score", value, MeasurementUnit::Dimensionless);
            w->emit(record);
        }
        w->flush();
    }
    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery query = overCells();
    query.selection(ObjectQuery().layer(nuclei)).histogram(edges, 3);
    const AggregateGroup group = single(query);
    EXPECT_EQ(group.belowFirstEdge(), 0);
    EXPECT_EQ(group.binAt(0), 1);
    EXPECT_EQ(group.binAt(1), 0);
    EXPECT_EQ(group.aboveLastEdge(), 1);
}

TEST_F(AggregateTest, SelectionPolygonIsExact) {
    // A triangle over cells 0-4 whose slanted edge leaves some boxes in reach but outside.
    const Point64 ring[] = {{0, 0}, {95, 0}, {0, 30}};
    Polygon triangle;
    triangle.addRing(ring, 3, false);
    for (const SpatialPredicate predicate :
         {SpatialPredicate::Intersects, SpatialPredicate::ContainedBy, SpatialPredicate::AnchorInside}) {
        const ObjectQuery selection = ObjectQuery().layer(cells).withinPolygon(triangle, predicate);
        AggregateQuery query = overCells();
        query.selection(selection);
        EXPECT_EQ(single(query).count(), store().objects().count(selection)) << static_cast<int>(predicate);
    }
    AggregateQuery contained = overCells();
    contained.selection(ObjectQuery().layer(cells).withinPolygon(triangle, SpatialPredicate::ContainedBy));
    EXPECT_EQ(single(contained).count(), 3);  // the edge is at y = 14.2 for x = 50, 7.9 for x = 70
    EXPECT_DOUBLE_EQ(single(contained).sum(), 0.6);
}

TEST_F(AggregateTest, PopulatedResultCopiesAssignsAndMoves) {
    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery query = overCells();
    query.groupByProducerLabel().percentile(50).histogram(edges, 3);
    const auto expectFigures = [&](const AggregateGroup& group) {
        EXPECT_EQ(group.label(), positive);
        EXPECT_STREQ(group.labelName(), "ki67 positive");
        EXPECT_EQ(group.count(), 3);
        EXPECT_EQ(group.max(), 0.3);
        ASSERT_EQ(group.percentileCount(), 1);
        EXPECT_EQ(group.percentileAt(0), 0.2);
        ASSERT_EQ(group.binCount(), 2);
        EXPECT_EQ(group.binAt(0), 1);
        EXPECT_EQ(group.belowFirstEdge(), 2);
    };

    AggregateResult original = aggregate(store(), query);
    AggregateResult copy(original);
    AggregateResult assigned;
    assigned = original;
    const AggregateResult moved(std::move(original));
    EXPECT_EQ(original.groupCount(), 0);
    AggregateResult moveAssigned;
    moveAssigned = std::move(copy);
    EXPECT_EQ(copy.groupCount(), 0);
    for (const AggregateResult* result : std::initializer_list<const AggregateResult*>{&assigned, &moved, &moveAssigned}) {
        ASSERT_EQ(result->groupCount(), 3);
        expectFigures(result->groupAt(0));
    }

    AggregateGroup group = moved.groupAt(0);
    AggregateGroup groupAssigned;
    groupAssigned = group;
    const AggregateGroup groupMoved(std::move(group));
    EXPECT_EQ(group.count(), 0);
    expectFigures(groupAssigned);
    expectFigures(groupMoved);
    AggregateGroup groupMoveAssigned;
    groupMoveAssigned = std::move(groupAssigned);
    EXPECT_EQ(groupAssigned.count(), 0);
    expectFigures(groupMoveAssigned);
}

TEST_F(AggregateTest, RegionsOfCountsByAnchorAndNestsRegions) {
    // Written out of ObjectId order: the groups are ordered by it all the same.
    const ObjectId r2 = addRegion(200, 200, 100);
    const ObjectId r3 = addRegion(20, 20, 20);
    const ObjectId r1 = addRegion(0, 0, 100);
    const ObjectId empty = addRegion(1000, 1000, 10);
    addNuclei({{25, 25}, {35, 35},     // in r3, so in r1 too
               {50, 50}, {98, 60},     // in r1; the second one's box leaves it
               {210, 210},             // in r2
               {198, 250},             // its box enters r2, its anchor does not
               {150, 150}});           // in no region
    const auto expectRegions = [&](const AggregateResult& result) {
        const std::pair<ObjectId, int64_t> expected[] = {{r1, 4}, {r3, 2}, {r2, 1}, {empty, 0}};
        for (int32_t i = 0; i < 4; ++i) {
            const AggregateGroup& group = result.groupAt(i);
            EXPECT_EQ(group.kind(), GroupBy::RegionsOf);
            EXPECT_EQ(group.object(), expected[i].first) << i;
            EXPECT_FALSE(group.label().isValid());
            EXPECT_EQ(group.count(), expected[i].second) << i;
        }
    };
    AggregateQuery query = nucleiByRegion();
    query.measurement("area").percentile(50).pixelSizeMicrometres(1.0);
    const AggregateResult result = aggregate(store(), query);
    ASSERT_EQ(result.groupCount(), 5);
    expectRegions(result);
    EXPECT_EQ(result.groupAt(0).sum(), 100.0);
    EXPECT_EQ(result.groupAt(1).percentileAt(0), 25.0);
    EXPECT_EQ(result.groupAt(3).densityPerSquareMillimetre(), 0.0);
    expectUnmeasured(result.groupAt(3));
    const AggregateGroup& ungrouped = result.groupAt(4);
    EXPECT_EQ(ungrouped.kind(), GroupBy::RegionsOf);
    EXPECT_FALSE(ungrouped.object().isValid());
    EXPECT_EQ(ungrouped.count(), 2);
    EXPECT_EQ(ungrouped.sum(), 50.0);
    EXPECT_TRUE(std::isnan(ungrouped.areaSquareMicrometres()));
    EXPECT_TRUE(std::isnan(ungrouped.densityPerSquareMillimetre()));
    EXPECT_TRUE(std::isnan(ungrouped.areaFraction()));

    query.includeUngrouped(false);
    const AggregateResult grouped = aggregate(store(), query);
    ASSERT_EQ(grouped.groupCount(), 4);
    expectRegions(grouped);
}

TEST_F(AggregateTest, RegionMembershipIsTheCursorsAnchorInside) {
    // A triangle with a hole: the bounding box alone would count too many.
    addRegion(1000, 1000, 10);  // declares the layer
    const Point64 outer[] = {{0, 0}, {100, 0}, {0, 100}};
    const Point64 hole[] = {{10, 10}, {30, 10}, {30, 30}, {10, 30}};
    Polygon triangle;
    triangle.addRing(outer, 3, false);
    triangle.addRing(hole, 4, true);
    ObjectRecord record;
    record.setLayer(regions);
    record.setGeometry(triangle);
    ObjectWriterPtr w = store().objects().writerForStage(regionStage);
    w->emit(record);
    w->flush();
    std::vector<Point64> anchors;
    for (int64_t y = 0; y < 100; y += 10) {
        for (int64_t x = 0; x < 100; x += 10) anchors.push_back({x, y});
    }
    addNuclei(anchors);

    const AggregateResult result = aggregate(store(), nucleiByRegion());
    ASSERT_EQ(result.groupCount(), 3);
    const int64_t inside = store().objects().count(
        ObjectQuery().layer(nuclei).withinPolygon(triangle, SpatialPredicate::AnchorInside));
    // 55 anchors have x + y < 100, whose pixel centres lie under the edge; 4 are in the hole.
    EXPECT_EQ(inside, 51);
    EXPECT_EQ(result.groupAt(0).count(), inside);
    EXPECT_EQ(result.groupAt(2).count(), 100 - inside);
}

TEST_F(AggregateTest, SharedEdgeAnchorIsCountedOnce) {
    addRegion(0, 0, 100);
    addRegion(100, 0, 100);
    addNuclei({{100, 10}, {100, 50}, {100, 90}});
    const AggregateResult result = aggregate(store(), nucleiByRegion());
    ASSERT_EQ(result.groupCount(), 2);  // none ungrouped
    EXPECT_EQ(result.groupAt(0).count() + result.groupAt(1).count(), 3);
}

TEST_F(AggregateTest, RegionsFilterNarrowsTheRegions) {
    const LabelId tumour = store().vocabulary().addLocal("tumour");
    const LabelId stroma = store().vocabulary().addLocal("stroma");
    const ObjectId first = addRegion(0, 0, 100, tumour);
    addRegion(200, 0, 100, stroma);
    const ObjectId second = addRegion(400, 0, 100, tumour);
    addNuclei({{10, 10}, {210, 10}, {410, 10}, {420, 10}});
    const AggregateResult result = aggregate(store(), nucleiByRegion(ObjectQuery().label(tumour)));
    ASSERT_EQ(result.groupCount(), 3);
    EXPECT_EQ(result.groupAt(0).object(), first);
    EXPECT_EQ(result.groupAt(0).count(), 1);
    EXPECT_EQ(result.groupAt(1).object(), second);
    EXPECT_EQ(result.groupAt(1).count(), 2);
    EXPECT_FALSE(result.groupAt(2).object().isValid());
    EXPECT_EQ(result.groupAt(2).count(), 1);  // the one in the stroma region
}

TEST_F(AggregateTest, RegionsAreReadWithTheSelectionsVisibility) {
    addRegion(0, 0, 100);
    addNuclei({{10, 10}});
    setStatus(regionStage, StageStatus::Running);
    // The regions query's own visibility is overridden.
    AggregateQuery query = nucleiByRegion(ObjectQuery().visibility(StageVisibility::IncludeInFlight));
    const AggregateResult hidden = aggregate(store(), query);
    ASSERT_EQ(hidden.groupCount(), 1);
    EXPECT_FALSE(hidden.groupAt(0).object().isValid());
    EXPECT_EQ(hidden.groupAt(0).count(), 1);
    query = nucleiByRegion();
    query.selection(ObjectQuery().layer(nuclei).visibility(StageVisibility::IncludeInFlight));
    const AggregateResult visible = aggregate(store(), query);
    ASSERT_EQ(visible.groupCount(), 1);
    EXPECT_TRUE(visible.groupAt(0).object().isValid());
    EXPECT_EQ(visible.groupAt(0).count(), 1);
}

TEST_F(AggregateTest, ImportedRegionWithoutAreaGetsADensity) {
    addRegion(0, 0, 100);
    addNuclei({{10, 10}, {30, 10}, {50, 10}, {70, 10}});
    AggregateQuery query = nucleiByRegion();
    query.statistic(Statistic::Density).pixelSizeMicrometres(0.5);
    const AggregateGroup group = single(query);
    EXPECT_DOUBLE_EQ(group.areaSquareMicrometres(), 2500.0);
    EXPECT_DOUBLE_EQ(group.densityPerSquareMillimetre(), 1600.0);
}

TEST_F(AggregateTest, AreaFractionUsesTheObjectsAreaMeasurement) {
    addRegion(0, 0, 100);
    addNuclei({{10, 10}, {30, 10}, {50, 10}, {70, 10}});  // 25 square pixels each
    AggregateQuery query = nucleiByRegion();
    query.statistic(Statistic::AreaFraction);
    EXPECT_DOUBLE_EQ(single(query).areaFraction(), 0.01);
    query.pixelSizeMicrometres(0.5);
    EXPECT_DOUBLE_EQ(single(query).areaFraction(), 0.01);
}

TEST_F(AggregateTest, AreaFractionIsNaNWhenNoObjectHasAnArea) {
    addRegion(0, 0, 100);    // two objects, neither with an area
    addRegion(200, 0, 100);  // two objects, one with an area
    addRegion(400, 0, 100);  // no object
    addNuclei({{210, 10}});
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    for (const int64_t x : {10, 30, 230}) w->emit(recordAt(nuclei, x, 10, 5));
    w->flush();
    const AggregateResult result = aggregate(store(), nucleiByRegion());
    ASSERT_EQ(result.groupCount(), 3);
    EXPECT_EQ(result.groupAt(0).count(), 2);
    EXPECT_TRUE(std::isnan(result.groupAt(0).areaFraction()));
    EXPECT_EQ(result.groupAt(1).count(), 2);
    EXPECT_DOUBLE_EQ(result.groupAt(1).areaFraction(), 0.0025);
    EXPECT_EQ(result.groupAt(2).count(), 0);
    EXPECT_EQ(result.groupAt(2).areaFraction(), 0.0);
}

TEST_F(AggregateTest, SelectionPolygonGivesTheAreaWithoutRegions) {
    // 200 x 50 pixels at 0.5 um: 2500 um2, holding the nine cells of 100 square pixels.
    const Point64 ring[] = {{0, 0}, {200, 0}, {200, 50}, {0, 50}};
    Polygon polygon;
    polygon.addRing(ring, 4, false);
    AggregateQuery query;
    query.selection(ObjectQuery().layer(cells).withinPolygon(polygon, SpatialPredicate::Intersects))
        .pixelSizeMicrometres(0.5);
    const AggregateGroup inside = single(query);
    EXPECT_DOUBLE_EQ(inside.areaSquareMicrometres(), 2500.0);
    EXPECT_DOUBLE_EQ(inside.densityPerSquareMillimetre(), 3600.0);
    EXPECT_DOUBLE_EQ(inside.areaFraction(), 0.09);

    // Every group of another grouping has the polygon's area.
    query.groupByProducerLabel();
    const AggregateResult labels = aggregate(store(), query);
    ASSERT_EQ(labels.groupCount(), 3);
    EXPECT_DOUBLE_EQ(labels.groupAt(0).densityPerSquareMillimetre(), 1200.0);
    EXPECT_DOUBLE_EQ(labels.groupAt(1).areaFraction(), 0.02);
    EXPECT_DOUBLE_EQ(labels.groupAt(2).areaSquareMicrometres(), 2500.0);

    AggregateQuery without = overCells();
    without.pixelSizeMicrometres(0.5);
    const AggregateGroup everywhere = single(without);
    EXPECT_TRUE(std::isnan(everywhere.areaSquareMicrometres()));
    EXPECT_TRUE(std::isnan(everywhere.densityPerSquareMillimetre()));
    EXPECT_TRUE(std::isnan(everywhere.areaFraction()));
}

TEST_F(AggregateTest, NoPixelSizeMeansNaNDensity) {
    addRegion(0, 0, 100);
    addNuclei({{10, 10}});
    AggregateQuery query = nucleiByRegion();
    query.statistic(Statistic::Density);
    const AggregateGroup group = single(query);
    EXPECT_EQ(group.count(), 1);
    EXPECT_TRUE(std::isnan(group.areaSquareMicrometres()));
    EXPECT_TRUE(std::isnan(group.densityPerSquareMillimetre()));
    EXPECT_DOUBLE_EQ(group.areaFraction(), 0.0025);
}

TEST_F(AggregateTest, RegionsOfRefusals) {
    const LayerId primitive = store().layers().declarePrimitive("glands");
    for (const LayerId layer : {primitive, LayerId(99)}) {
        AggregateQuery query = overCells();
        query.groupByRegionsOf(layer);
        const std::string text = "aggregate: layer " + std::to_string(layer.value()) + " is not semantic";
        expectStoreRefusal(store(), query, text.c_str());
    }
    AggregateQuery query = overCells();
    query.groupByRegionsOf(cells, ObjectQuery().layer(nuclei));
    expectRefusal(query, "the regions query names another layer");
    EXPECT_THROW(aggregate(store(), query), InvalidArgumentError);
    query.groupByRegionsOf(cells).selection(
        ObjectQuery().layer(nuclei).withinPolygon(square(), SpatialPredicate::AnchorInside));
    expectRefusal(query, "RegionsOf and a selection polygon cannot be combined");
    EXPECT_THROW(aggregate(store(), query), InvalidArgumentError);

    // A bad value in the regions query is refused as this operation's.
    query = overCells();
    query.groupByRegionsOf(cells, ObjectQuery().labelFilter(static_cast<LabelFilter>(7)));
    expectStoreRefusal(store(), query, "is not a LabelFilter");

    // A closed store is no layer refusal.
    query = overCells();
    query.groupByRegionsOf(cells);
    store().close();
    EXPECT_THROW(aggregate(store(), query), IoError);
}

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
TEST_F(AggregateTest, CancellationBetweenRegions) {
    addRegion(0, 0, 100);
    addRegion(200, 0, 100);
    std::vector<Point64> anchors{{210, 10}};
    for (int64_t i = 0; i < 5000; ++i) anchors.push_back({i % 100, i / 100});  // all in the first region
    addNuclei(anchors, 1);

    struct Hook {
        CancellationSource source;
        bool cancel = false;
        int calls = 0;
        static void run(void* state) {
            Hook& hook = *static_cast<Hook*>(state);
            ++hook.calls;
            if (hook.cancel) hook.source.cancel();
        }
    } hook;
    struct Unhook {
        ~Unhook() { detail::setAggregateRegionHookForTesting(nullptr, nullptr); }
    } unhook;
    detail::setAggregateRegionHookForTesting(&Hook::run, &hook);

    const AggregateResult result = aggregate(store(), nucleiByRegion(), hook.source.token());
    ASSERT_EQ(result.groupCount(), 2);
    EXPECT_EQ(result.groupAt(0).count(), 5000);
    EXPECT_EQ(hook.calls, 2);

    hook.calls = 0;
    hook.cancel = true;
    EXPECT_THROW(aggregate(store(), nucleiByRegion(), hook.source.token()), CancelledError);
    EXPECT_EQ(hook.calls, 1);  // the second region was never visited
}
#endif

TEST_F(AggregateTest, StoreLevelRefusals) {
    AggregateQuery query = overCells();
    query.groupByLabelsOf(StageId(99));
    expectStoreRefusal(store(), query, "aggregate: stage 99 is not declared");
    query = overCells();
    query.selection(ObjectQuery().labelFilter(static_cast<LabelFilter>(7)));
    expectStoreRefusal(store(), query, "is not a LabelFilter");
    EXPECT_THROW(aggregate(store(), AggregateQuery()), InvalidArgumentError);  // validate() runs first

    store().close();
    EXPECT_THROW(aggregate(store(), overCells()), IoError);
}

TEST_F(AggregateTest, CancelledTokenRefusesBeforeReading) {
    CancellationSource source;
    AggregateQuery query = overCells();
    EXPECT_NO_THROW(aggregate(store(), query, source.token()));
    source.cancel();
    EXPECT_THROW(aggregate(store(), query, source.token()), CancelledError);
    // Before the store is read: neither the unknown stage nor the closed store is reached.
    query.groupByLabelsOf(StageId(99));
    EXPECT_THROW(aggregate(store(), query, source.token()), CancelledError);
    store().close();
    EXPECT_THROW(aggregate(store(), query, source.token()), CancelledError);
}

TEST_F(AggregateTest, ToJsonMatchesTheGolden) {
    const ObjectId region = addRegion(20, 20, 50);
    {
        const std::pair<Point64, double> scored[] = {
            {{30, 30}, 0.25}, {{40, 30}, 0.5}, {{30, 40}, 0.5}, {{40, 40}, 0.75}, {{200, 200}, 0.9}};
        ObjectWriterPtr w = store().objects().writerForStage(seg);
        for (const auto& [anchor, score] : scored) {
            ObjectRecord record = recordAt(nuclei, anchor.x, anchor.y, 5);
            record.measurements().set("score", score, MeasurementUnit::Dimensionless);
            w->emit(record);
        }
        w->flush();
    }
    const double edges[] = {0.25, 0.55, 0.85};
    AggregateQuery query = nucleiByRegion();
    query.measurement("score")
        .statistic(Statistic::Mean)
        .percentile(50)
        .histogram(edges, 3)
        .statistic(Statistic::Density)
        .pixelSizeMicrometres(1.0);
    const std::string golden =
        R"({"measurement":"score","groupBy":"RegionsOf",)"
        R"("statistics":["Count","Mean","Percentile","Histogram","Density"],)"
        R"("areaUnit":"um2","densityUnit":"per_mm2","groups":[)"
        R"({"key":{"object":{"layer":)" +
        std::to_string(region.layer().value()) +
        R"(,"anchor":[20,20]}},"count":4,"measured":4,"mean":0.5,"percentiles":[{"p":50.0,"value":0.5}],)"
        R"("histogram":{"edges":[0.25,0.55,0.85],"counts":[3,1],"below":0,"above":0},)"
        R"("areaSquareMicrometres":2500.0,"densityPerSquareMillimetre":1600.0},)"
        R"({"key":null,"count":1,"measured":1,"mean":0.9,"percentiles":[{"p":50.0,"value":0.9}],)"
        R"("histogram":{"edges":[0.25,0.55,0.85],"counts":[0,0],"below":0,"above":1}}]})";
    EXPECT_EQ(jsonOf(aggregate(store(), query)), golden);

    // Without a pixel size there are no unit keys; an area needs one, a fraction does not.
    AggregateQuery byLabel = overCells();
    byLabel.groupByProducerLabel()
        .statistic(Statistic::Sum)
        .statistic(Statistic::Min)
        .statistic(Statistic::Max)
        .statistic(Statistic::Density)
        .statistic(Statistic::AreaFraction);
    EXPECT_EQ(jsonOf(aggregate(store(), byLabel.statistic(Statistic::StdDev).includeUngrouped(true)
                                            .selection(ObjectQuery().layer(cells).withinPolygon(square(), SpatialPredicate::Intersects)))),
              R"({"measurement":"score","groupBy":"ProducerLabel",)"
              R"("statistics":["Count","Sum","StdDev","Min","Max","Density","AreaFraction"],"groups":[)"
              R"({"key":{"label":"ki67 positive"},"count":1,"measured":1,"sum":0.1,"stdDev":0.0,)"
              R"("min":0.1,"max":0.1,"areaFraction":1.0}]})");
    byLabel = overCells();
    byLabel.groupByProducerLabel().statistic(Statistic::Min).statistic(Statistic::Max);
    EXPECT_EQ(jsonOf(aggregate(store(), byLabel)),
              R"({"measurement":"score","groupBy":"ProducerLabel","statistics":["Count","Min","Max"],"groups":[)"
              R"({"key":{"label":"ki67 positive"},"count":3,"measured":3,"min":0.1,"max":0.3},)"
              R"({"key":{"label":"ki67 negative"},"count":2,"measured":2,"min":0.4,"max":0.5},)"
              R"({"key":null,"count":4,"measured":4,"min":0.6,"max":0.9}]})");
}

TEST_F(AggregateTest, ToJsonLeavesOutWhatIsUndefined) {
    const double edges[] = {0.0, 1.0};
    AggregateQuery query = overCells("absent");
    query.statistic(Statistic::Mean).percentile(50).histogram(edges, 2);
    EXPECT_EQ(jsonOf(aggregate(store(), query)),
              R"({"measurement":"absent","groupBy":"None",)"
              R"("statistics":["Count","Mean","Percentile","Histogram"],"groups":[)"
              R"({"key":null,"count":9,"measured":0,"histogram":{"edges":[0.0,1.0],"counts":[0],"below":0,"above":0}}]})");

    // JSON has no infinity: the field is left out as a NaN is.
    ObjectWriterPtr w = store().objects().writerForStage(seg);
    ObjectRecord record = recordAt(nuclei, 0, 100, 10);
    record.measurements().set("unbounded", kInfinity, MeasurementUnit::Dimensionless);
    w->emit(record);
    w->flush();
    AggregateQuery unbounded;
    unbounded.selection(ObjectQuery().layer(nuclei)).measurement("unbounded").statistic(Statistic::Max).percentile(50);
    EXPECT_EQ(jsonOf(aggregate(store(), unbounded)),
              R"({"measurement":"unbounded","groupBy":"None","statistics":["Count","Max","Percentile"],"groups":[)"
              R"({"key":null,"count":1,"measured":1,"percentiles":[{"p":50.0}]}]})");

    EXPECT_EQ(jsonOf(AggregateResult()), R"({"groupBy":"None","statistics":["Count"],"groups":[]})");
}

TEST_F(AggregateTest, ToJsonReportsTheLengthAndTruncates) {
    const AggregateResult result = aggregate(store(), overCells());
    const std::string whole = jsonOf(result);
    const int32_t length = static_cast<int32_t>(whole.size());
    char buffer[16];
    std::fill(std::begin(buffer), std::end(buffer), 'x');
    EXPECT_EQ(result.toJson(buffer, 0), length);
    EXPECT_EQ(buffer[0], 'x');
    EXPECT_EQ(result.toJson(nullptr, 100), length);
    EXPECT_EQ(result.toJson(buffer, 8), length);
    EXPECT_STREQ(buffer, whole.substr(0, 7).c_str());
    EXPECT_EQ(buffer[8], 'x');
}

namespace {

constexpr int64_t kGridPerRow = 1000;

// Writes `count` 4 x 4 squares, 10 apart in rows of 1000, into `layer`; square i has score
// (i mod 100) / 100.
void writeGrid(Store& store, StageId stage, LayerId layer, int64_t count) {
    ObjectWriterPtr w = store.objects().writerForStage(stage);
    for (int64_t i = 0; i < count; ++i) {
        const int64_t x = i % kGridPerRow * 10;
        const int64_t y = i / kGridPerRow * 10;
        const Point64 ring[] = {{x, y}, {x + 4, y}, {x + 4, y + 4}, {x, y + 4}};
        Polygon polygon;
        polygon.addRing(ring, 4, false);
        ObjectRecord record;
        record.setLayer(layer);
        record.setGeometry(polygon);
        record.measurements().set("score", static_cast<double>(i % 100) / 100.0, MeasurementUnit::Dimensionless);
        w->emit(record);
        if ((i + 1) % 10000 == 0) w->flush();
    }
    w->flush();
}

// Mean, median and a 10-edge histogram of the grid's scores.
AggregateQuery gridSummary(LayerId layer) {
    double edges[10];
    for (int k = 0; k < 10; ++k) edges[k] = (10 * k + 5) / 100.0;
    AggregateQuery query;
    query.selection(ObjectQuery().layer(layer))
        .measurement("score")
        .statistic(Statistic::Mean)
        .percentile(50)
        .histogram(edges, 10);
    return query;
}

// The figures of a grid of `count` squares, a multiple of 100.
void expectGridFigures(const AggregateResult& result, int64_t count) {
    ASSERT_EQ(result.groupCount(), 1);
    const AggregateGroup& group = result.groupAt(0);
    EXPECT_EQ(group.count(), count);
    EXPECT_EQ(group.measured(), count);
    EXPECT_NEAR(group.mean(), 0.495, 1e-9);
    ASSERT_EQ(group.percentileCount(), 1);
    EXPECT_EQ(group.percentileAt(0), 0.49);  // rank count / 2, the last of the 49s
    EXPECT_EQ(group.belowFirstEdge(), count / 100 * 5);
    ASSERT_EQ(group.binCount(), 9);
    for (int32_t i = 0; i < group.binCount(); ++i) EXPECT_EQ(group.binAt(i), count / 100 * 10) << i;
    EXPECT_EQ(group.aboveLastEdge(), count / 100 * 5);
}

} // namespace

TEST_F(AggregateTest, TwentyThousandObjectsSummarised) {
    const LayerId grid = store().layers().declareSemantic("grid", store().layers().pixelLayer());
    writeGrid(store(), seg, grid, 20000);
    expectGridFigures(aggregate(store(), gridSummary(grid)), 20000);
}

// The design's budget: a million objects in under 20 s. The second figure, with a selection
// polygon covering the grid, is printed only: SQLite then sorts the geometry blobs too.
// Run: --gtest_also_run_disabled_tests --gtest_filter=AggregateTest.DISABLED_Million*
TEST_F(AggregateTest, DISABLED_MillionObjectsSummarisedWithinBudget) {
    constexpr int64_t kCount = 1000000;
    const LayerId grid = store().layers().declareSemantic("grid", store().layers().pixelLayer());
    writeGrid(store(), seg, grid, kCount);
    const auto timed = [&](const AggregateQuery& query, const char* name) {
        const auto start = std::chrono::steady_clock::now();
        const AggregateResult result = aggregate(store(), query);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << name << ": " << seconds << " s" << std::endl;
        expectGridFigures(result, kCount);
        return seconds;
    };
    AggregateQuery query = gridSummary(grid);
    EXPECT_LT(timed(query, "aggregate of 1,000,000 objects"), 20.0);

    const Point64 ring[] = {{0, 0}, {10010, 0}, {10010, 10010}, {0, 10010}};
    Polygon cover;
    cover.addRing(ring, 4, false);
    query.selection(ObjectQuery().layer(grid).withinPolygon(cover, SpatialPredicate::Intersects));
    timed(query, "the same within a covering polygon");
}
