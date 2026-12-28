// Requirements: UR-RES-22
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

#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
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
