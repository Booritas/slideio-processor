// Requirements: UR-RES-22
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/storage/aggregate_query.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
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
