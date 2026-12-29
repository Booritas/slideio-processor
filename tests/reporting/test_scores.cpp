// Requirements: UR-CLS-2
#include "storage/store_fixture.hpp"

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/reporting/reporting.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>
#include <slideio/processor/storage/store.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;

namespace {

ScoreSummary four(int64_t b0, int64_t b1, int64_t b2, int64_t b3, int32_t positiveFrom = 1,
                  int32_t minimumCells = 1) {
    const int64_t counts[] = {b0, b1, b2, b3};
    return ScoreSummary::fromCounts(counts, 4, 0, positiveFrom, minimumCells);
}

ScoreSummary two(int64_t b0, int64_t b1) {
    const int64_t counts[] = {b0, b1};
    return ScoreSummary::fromCounts(counts, 2, 0, 1, 1);
}

std::string json(const ScoreSummary& summary) {
    const int32_t length = summary.toJson(nullptr, 0);
    std::vector<char> buffer(static_cast<size_t>(length) + 1);
    EXPECT_EQ(length, summary.toJson(buffer.data(), length + 1));
    return std::string(buffer.data());
}

std::string refusal(const int64_t* perBin, int32_t bins, int64_t unclassified, int32_t positiveFrom,
                    int32_t minimumCells) {
    try {
        ScoreSummary::fromCounts(perBin, bins, unclassified, positiveFrom, minimumCells);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "no refusal";
}

void expectEmpty(const ScoreSummary& summary) {
    EXPECT_EQ(0, summary.bins());
    EXPECT_EQ(0, summary.positiveFrom());
    EXPECT_EQ(0, summary.minimumCells());
    EXPECT_EQ(0, summary.cells());
    EXPECT_EQ(0, summary.unclassified());
    EXPECT_EQ(0, summary.positive());
    EXPECT_FALSE(summary.scored());
    EXPECT_TRUE(std::isnan(summary.positivity()));
    EXPECT_TRUE(std::isnan(summary.hScore()));
    EXPECT_TRUE(std::isnan(summary.allred()));
}

} // namespace

TEST(ScoreSummary, DefaultIsEmpty) {
    expectEmpty(ScoreSummary());
}

TEST(ScoreSummary, CopiesAndMoves) {
    ScoreSummary source = four(4, 2, 2, 6);
    const ScoreSummary copy(source);
    ScoreSummary assigned;
    assigned = source;
    const ScoreSummary moved(std::move(source));
    EXPECT_EQ(14, copy.cells());
    EXPECT_EQ(14, assigned.cells());
    EXPECT_EQ(14, moved.cells());
    expectEmpty(source);
    ScoreSummary target;
    target = std::move(assigned);
    EXPECT_EQ(14, target.cells());
    expectEmpty(assigned);
}

TEST(ScoreSummary, HandValuesOverFourBins) {
    const ScoreSummary s = four(4, 2, 2, 6);
    EXPECT_EQ(4, s.bins());
    EXPECT_EQ(1, s.positiveFrom());
    EXPECT_EQ(1, s.minimumCells());
    EXPECT_EQ(4, s.binCount(0));
    EXPECT_EQ(2, s.binCount(1));
    EXPECT_EQ(2, s.binCount(2));
    EXPECT_EQ(6, s.binCount(3));
    EXPECT_EQ(14, s.cells());
    EXPECT_EQ(0, s.unclassified());
    EXPECT_EQ(10, s.positive());
    EXPECT_TRUE(s.scored());
    EXPECT_DOUBLE_EQ(10.0 / 14.0, s.positivity());
    EXPECT_DOUBLE_EQ(2400.0 / 14.0, s.hScore());
    EXPECT_DOUBLE_EQ(7.0, s.allred());
}

TEST(ScoreSummary, HScoreZeroAndThreeHundred) {
    const ScoreSummary none = four(3, 0, 0, 0);
    EXPECT_DOUBLE_EQ(0.0, none.hScore());
    EXPECT_DOUBLE_EQ(0.0, none.allred());
    EXPECT_DOUBLE_EQ(0.0, none.positivity());
    const ScoreSummary all = four(0, 0, 0, 4);
    EXPECT_DOUBLE_EQ(300.0, all.hScore());
    EXPECT_DOUBLE_EQ(8.0, all.allred());
    EXPECT_DOUBLE_EQ(1.0, all.positivity());
}

TEST(ScoreSummary, AllredProportionBoundaries) {
    // Every positive cell is in bin 1: the intensity score is 1.
    const std::pair<int64_t, double> cases[] = {{0, 0.0},   {9, 2.0},   {10, 3.0},
                                                {100, 3.0}, {101, 4.0}, {333, 4.0},
                                                {334, 5.0}, {666, 5.0}, {667, 6.0}};
    for (const auto& [positive, allred] : cases)
        EXPECT_DOUBLE_EQ(allred, four(1000 - positive, positive, 0, 0).allred()) << positive;
}

TEST(ScoreSummary, AllredProportionBandsEndAtOneThirdAndTwoThirds) {
    struct Case {
        int64_t positive;
        int64_t cells;
        double proportion;
    };
    const Case cases[] = {{1, 3, 3.0},    {2, 3, 4.0},    {10, 30, 3.0},  {11, 30, 4.0}, {20, 30, 4.0},
                          {21, 30, 5.0},  {33, 100, 3.0}, {34, 100, 4.0}, {66, 100, 4.0}, {67, 100, 5.0}};
    // Every positive cell is in bin 1: the intensity score is 1.
    for (const Case& c : cases)
        EXPECT_DOUBLE_EQ(c.proportion + 1.0, four(c.cells - c.positive, c.positive, 0, 0).allred())
            << c.positive << " of " << c.cells;
}

TEST(ScoreSummary, CountsBeyondInt32) {
    const ScoreSummary s = four(3'000'000'000, 0, 0, 3'000'000'000);
    EXPECT_EQ(6'000'000'000, s.cells());
    EXPECT_EQ(3'000'000'000, s.positive());
    EXPECT_DOUBLE_EQ(0.5, s.positivity());
    EXPECT_DOUBLE_EQ(150.0, s.hScore());
    EXPECT_DOUBLE_EQ(4.0 + 3.0, s.allred());
}

TEST(ScoreSummary, AllredIntensityRoundsHalfUp) {
    // Every cell is positive: the proportion score is 5.
    EXPECT_DOUBLE_EQ(5.0 + 2.0, four(0, 1, 1, 0).allred());
    EXPECT_DOUBLE_EQ(5.0 + 1.0, four(0, 2, 1, 0).allred());
    EXPECT_DOUBLE_EQ(5.0 + 3.0, four(0, 0, 1, 1).allred());
    EXPECT_DOUBLE_EQ(5.0 + 3.0, four(0, 0, 0, 3, 2).allred());
    EXPECT_DOUBLE_EQ(5.0 + 1.0, four(0, 4, 0, 0).allred());
}

TEST(ScoreSummary, PositiveFromShiftsThePositiveSet) {
    const ScoreSummary s = four(4, 2, 2, 6, 2);
    EXPECT_EQ(2, s.positiveFrom());
    EXPECT_EQ(8, s.positive());
    EXPECT_DOUBLE_EQ(8.0 / 14.0, s.positivity());
    EXPECT_DOUBLE_EQ(2400.0 / 14.0, s.hScore());
    EXPECT_DOUBLE_EQ(4.0 + 3.0, s.allred());
}

TEST(ScoreSummary, NoPositiveCellGivesZeroScores) {
    const ScoreSummary s = four(5, 0, 0, 0);
    EXPECT_EQ(0, s.positive());
    EXPECT_DOUBLE_EQ(0.0, s.positivity());
    EXPECT_DOUBLE_EQ(0.0, s.hScore());
    EXPECT_DOUBLE_EQ(0.0, s.allred());
    EXPECT_TRUE(s.scored());
}

TEST(ScoreSummary, TwoBinsHaveNoHScoreOrAllred) {
    const ScoreSummary s = two(3, 7);
    EXPECT_EQ(2, s.bins());
    EXPECT_EQ(10, s.cells());
    EXPECT_EQ(7, s.positive());
    EXPECT_DOUBLE_EQ(0.7, s.positivity());
    EXPECT_TRUE(std::isnan(s.hScore()));
    EXPECT_TRUE(std::isnan(s.allred()));
}

TEST(ScoreSummary, MinimumCellsWithholds) {
    const ScoreSummary few = four(1, 1, 1, 1, 1, 5);
    EXPECT_FALSE(few.scored());
    EXPECT_EQ(4, few.cells());
    EXPECT_EQ(3, few.positive());
    EXPECT_TRUE(std::isnan(few.positivity()));
    EXPECT_TRUE(std::isnan(few.hScore()));
    EXPECT_TRUE(std::isnan(few.allred()));

    const ScoreSummary empty = four(0, 0, 0, 0, 1, 0);
    EXPECT_TRUE(empty.scored());
    EXPECT_TRUE(std::isnan(empty.positivity()));
    EXPECT_TRUE(std::isnan(empty.hScore()));
    EXPECT_TRUE(std::isnan(empty.allred()));
}

TEST(ScoreSummary, Refusals) {
    const int64_t good[] = {1, 1, 1, 1};
    const int64_t negative[] = {1, -1, 1, 1};
    const std::string prefix = "ScoreSummary::fromCounts: ";
    EXPECT_EQ(prefix + "bins must be 2 or 4", refusal(good, 3, 0, 1, 1));
    EXPECT_EQ(prefix + "perBin must not be null", refusal(nullptr, 4, 0, 1, 1));
    EXPECT_EQ(prefix + "counts must not be negative", refusal(negative, 4, 0, 1, 1));
    EXPECT_EQ(prefix + "counts must not be negative", refusal(good, 4, -1, 1, 1));
    EXPECT_EQ(prefix + "positiveFrom must be at least 1 and below bins", refusal(good, 4, 0, 0, 1));
    EXPECT_EQ(prefix + "positiveFrom must be at least 1 and below bins", refusal(good, 4, 0, 4, 1));
    EXPECT_EQ(prefix + "minimumCells must not be negative", refusal(good, 4, 0, 1, -1));

    const ScoreSummary s = four(1, 1, 1, 1);
    for (const int32_t bin : {4, -1}) {
        try {
            s.binCount(bin);
            ADD_FAILURE() << "no refusal for bin " << bin;
        } catch (const InvalidArgumentError& e) {
            EXPECT_STREQ("ScoreSummary: bin index out of range", e.what());
        }
    }
}

TEST(ScoreSummary, ToJsonGolden) {
    const ScoreSummary s = four(4, 2, 2, 6);
    EXPECT_EQ("{\"bins\":4,\"positiveFrom\":1,\"minimumCells\":1,\"cells\":14,\"unclassified\":0,"
              "\"counts\":[4,2,2,6],\"positive\":10,\"positivity\":0.7142857142857143,"
              "\"hScore\":171.42857142857142,\"allred\":7.0}",
              json(s));
    EXPECT_EQ("{\"bins\":2,\"positiveFrom\":1,\"minimumCells\":1,\"cells\":10,\"unclassified\":0,"
              "\"counts\":[3,7],\"positive\":7,\"positivity\":0.7}",
              json(two(3, 7)));
    const int64_t counts[] = {1, 1, 1, 1};
    EXPECT_EQ("{\"bins\":4,\"positiveFrom\":1,\"minimumCells\":5,\"cells\":4,\"unclassified\":2,"
              "\"counts\":[1,1,1,1],\"positive\":3}",
              json(ScoreSummary::fromCounts(counts, 4, 2, 1, 5)));

    const int32_t length = s.toJson(nullptr, 0);
    char one[2] = {'x', 'y'};
    EXPECT_EQ(length, s.toJson(one, 1));
    EXPECT_EQ('\0', one[0]);
    EXPECT_EQ('y', one[1]);
    EXPECT_EQ(length, s.toJson(one, 0));
    EXPECT_EQ(length, s.toJson(nullptr, 100));
}

TEST(ScoreSummary, FromCountsHasNoClassifier) {
    const ScoreSummary s = four(4, 2, 2, 6);
    EXPECT_STREQ("", s.classifier());
    EXPECT_STREQ("", s.classMeasurement());
    const std::string text = json(s);
    EXPECT_EQ(std::string::npos, text.find("\"classifier\""));
    EXPECT_EQ(std::string::npos, text.find("\"classMeasurement\""));
    EXPECT_STREQ("", ScoreSummary().classifier());
    EXPECT_STREQ("", ScoreSummary().classMeasurement());
}

namespace {

Polygon boxPolygon(int64_t x, int64_t y, int64_t width, int64_t height) {
    const Point64 ring[] = {{x, y}, {x + width, y}, {x + width, y + height}, {x, y + height}};
    Polygon polygon;
    polygon.addRing(ring, 4, false);
    return polygon;
}

// Twenty 10 x 10 cells anchored at (20 i, 0), written by the Complete stage `seg`; the
// Complete stage `classify` asserts `class` on cells 0-17 as 7 x 0, 2 x 1, 2 x 2, 7 x 3.
class ScoreSummaryStore : public StoreFixture {
protected:
    static constexpr int kFixtureCells = 20;

    void SetUp() override {
        StoreFixture::SetUp();
        cells = store().layers().declareSemantic("cells", store().layers().pixelLayer());
        seg = store().stageStateWriter().declare("seg", "");
        ObjectWriterPtr w = store().objects().writerForStage(seg);
        for (int i = 0; i < kFixtureCells; ++i) emitCell(*w, cells, i * 20, 0);
        w->flush();
        setStatus(seg, StageStatus::Complete);
        std::vector<double> classes;
        classes.insert(classes.end(), 7, 0.0);
        classes.insert(classes.end(), 2, 1.0);
        classes.insert(classes.end(), 2, 2.0);
        classes.insert(classes.end(), 7, 3.0);
        classify = assertClasses("classify", classes);
    }

    static void emitCell(ObjectWriter& writer, LayerId layer, int64_t x, int64_t y) {
        ObjectRecord record;
        record.setLayer(layer);
        record.setGeometry(boxPolygon(x, y, 10, 10));
        writer.emit(record);
    }

    void setStatus(StageId stage, StageStatus status) {
        store().stageStateWriter().setStatus(stage, status);
    }
    ObjectId cell(int i) const { return ObjectId::fromAnchor(cells, Point64{i * 20, 0}); }

    // Declares `name`, asserts values[i] as `class` on cell i and completes the stage.
    StageId assertClasses(const char* name, const std::vector<double>& values) {
        const StageId stage = store().stageStateWriter().declare(name, "");
        AnnotationWriterPtr w = store().annotations().writerForStage(stage);
        for (size_t i = 0; i < values.size(); ++i)
            w->assertMeasurement(cell(static_cast<int>(i)), "class", values[i],
                                 MeasurementUnit::Dimensionless);
        w->flush();
        setStatus(stage, StageStatus::Complete);
        return stage;
    }

    ObjectQuery allCells() const { return ObjectQuery().layer(cells); }

    // Writes `count` cells, a multiple of 4, in rows of 1000 into a layer of their own,
    // asserts class i % 4 on cell i, and checks the summary of them; returns its time.
    double timedGridSummary(int64_t count) {
        const LayerId grid = store().layers().declareSemantic("grid", store().layers().pixelLayer());
        const auto anchor = [](int64_t i) { return Point64{i % 1000 * 20, i / 1000 * 20}; };
        ObjectWriterPtr objects = store().objects().writerForStage(seg);
        for (int64_t i = 0; i < count; ++i) {
            emitCell(*objects, grid, anchor(i).x, anchor(i).y);
            if ((i + 1) % 10000 == 0) objects->flush();
        }
        objects->flush();
        const StageId stage = store().stageStateWriter().declare("grade", "");
        AnnotationWriterPtr classes = store().annotations().writerForStage(stage);
        for (int64_t i = 0; i < count; ++i) {
            classes->assertMeasurement(ObjectId::fromAnchor(grid, anchor(i)), "class",
                                       static_cast<double>(i % 4), MeasurementUnit::Dimensionless);
            if ((i + 1) % 10000 == 0) classes->flush();
        }
        classes->flush();
        setStatus(stage, StageStatus::Complete);

        const auto start = std::chrono::steady_clock::now();
        const ScoreSummary s = scoreSummary(store(), ObjectQuery().layer(grid), stage, 4, 1);
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        EXPECT_EQ(count, s.cells());
        EXPECT_EQ(0, s.unclassified());
        for (int32_t b = 0; b < 4; ++b) EXPECT_EQ(count / 4, s.binCount(b)) << b;
        EXPECT_DOUBLE_EQ(150.0, s.hScore());
        return seconds;
    }

    LayerId cells;
    StageId seg;
    StageId classify;
};

void expectCounts(const ScoreSummary& summary, const std::vector<int64_t>& counts,
                  int64_t unclassified) {
    ASSERT_EQ(static_cast<int32_t>(counts.size()), summary.bins());
    int64_t total = 0;
    for (int32_t b = 0; b < summary.bins(); ++b) {
        EXPECT_EQ(counts[static_cast<size_t>(b)], summary.binCount(b)) << b;
        total += counts[static_cast<size_t>(b)];
    }
    EXPECT_EQ(total, summary.cells());
    EXPECT_EQ(unclassified, summary.unclassified());
}

void expectWholeLayer(const ScoreSummary& s) {
    expectCounts(s, {7, 2, 2, 7}, 2);
    EXPECT_EQ(18, s.cells());
    EXPECT_EQ(11, s.positive());
    EXPECT_EQ(1, s.minimumCells());
    EXPECT_DOUBLE_EQ(11.0 / 18.0, s.positivity());
    EXPECT_DOUBLE_EQ(150.0, s.hScore());
    EXPECT_DOUBLE_EQ(4.0 + 2.0, s.allred());
}

} // namespace

TEST_F(ScoreSummaryStore, SummarisesTheWholeLayer) {
    expectWholeLayer(scoreSummary(store(), allCells(), classify, 4, 1));
}

TEST_F(ScoreSummaryStore, SummarisesASelection) {
    const ObjectQuery selection = ObjectQuery().layer(cells).withinPolygon(
        boxPolygon(0, 0, 100, 20), SpatialPredicate::AnchorInside);
    const ScoreSummary s = scoreSummary(store(), selection, classify, 4, 1);
    expectCounts(s, {5, 0, 0, 0}, 0);
    EXPECT_DOUBLE_EQ(0.0, s.hScore());
}

TEST_F(ScoreSummaryStore, NamesTheStage) {
    const StageId other = assertClasses("other", std::vector<double>(kFixtureCells, 3.0));
    expectWholeLayer(scoreSummary(store(), allCells(), classify, 4, 1));
    expectCounts(scoreSummary(store(), allCells(), other, 4, 1), {0, 0, 0, 20}, 0);
}

TEST_F(ScoreSummaryStore, NamesTheClassifierInTheJson) {
    const ScoreSummary s = scoreSummary(store(), allCells(), classify, 4, 1);
    EXPECT_STREQ("classify", s.classifier());
    EXPECT_STREQ("class", s.classMeasurement());
    const std::string text = json(s);
    EXPECT_NE(std::string::npos,
              text.find("\"allred\":6.0,\"classifier\":\"classify\",\"classMeasurement\":\"class\"}"))
        << text;

    ScoreSummary copy(s);
    EXPECT_STREQ("classify", copy.classifier());
    const ScoreSummary moved(std::move(copy));
    EXPECT_STREQ("class", moved.classMeasurement());
    EXPECT_STREQ("", copy.classifier());
    EXPECT_STREQ("", copy.classMeasurement());
}

TEST_F(ScoreSummaryStore, ClassValuesOutsideTheBinsAreUnclassified) {
    // Cell 0 lands in bin 1. There is no NaN case: AnnotationWriter refuses a value
    // that is not finite.
    const StageId odd = assertClasses("odd", {1.5, -1.0, 4.0});
    expectCounts(scoreSummary(store(), allCells(), odd, 4, 1), {0, 1, 0, 0}, 19);
}

TEST_F(ScoreSummaryStore, ARunningClassifierIsInvisibleUnderCompletedOnly) {
    setStatus(classify, StageStatus::Running);
    const ScoreSummary completedOnly = scoreSummary(store(), allCells(), classify, 4, 1);
    expectCounts(completedOnly, {0, 0, 0, 0}, 20);
    EXPECT_FALSE(completedOnly.scored());
    expectWholeLayer(scoreSummary(
        store(), allCells().visibility(StageVisibility::IncludeInFlight), classify, 4, 1));
}

TEST_F(ScoreSummaryStore, TwoBins) {
    std::vector<double> values(12, 0.0);
    values.insert(values.end(), 8, 1.0);
    const StageId binary = assertClasses("binary", values);
    const ScoreSummary s = scoreSummary(store(), allCells(), binary, 2, 1);
    expectCounts(s, {12, 8}, 0);
    EXPECT_DOUBLE_EQ(0.4, s.positivity());
    EXPECT_TRUE(std::isnan(s.hScore()));
    EXPECT_TRUE(std::isnan(s.allred()));
}

TEST_F(ScoreSummaryStore, Refusals) {
    const auto refusalOf = [this](StageId stage, int32_t bins, int32_t positiveFrom,
                                  const char* measurement) -> std::string {
        try {
            scoreSummary(store(), allCells(), stage, bins, positiveFrom, measurement);
        } catch (const InvalidArgumentError& e) {
            return e.what();
        }
        return "no refusal";
    };
    const std::string prefix = "scoreSummary: ";
    // An undeclared stage shows that the argument refusals come before the store is read.
    const StageId unknown(999);
    EXPECT_EQ(prefix + "bins must be 2 or 4", refusalOf(unknown, 3, 1, "class"));
    EXPECT_EQ(prefix + "positiveFrom must be at least 1 and below bins",
              refusalOf(unknown, 4, 0, "class"));
    EXPECT_EQ(prefix + "positiveFrom must be at least 1 and below bins",
              refusalOf(unknown, 4, 4, "class"));
    EXPECT_EQ(prefix + "classMeasurement must not be empty", refusalOf(unknown, 4, 1, ""));
    EXPECT_EQ(prefix + "classMeasurement must not be empty", refusalOf(unknown, 4, 1, nullptr));
    EXPECT_EQ("aggregate: stage 999 is not declared", refusalOf(unknown, 4, 1, "class"));
    // An invalid id would clear assertedBy() and score whatever value is visible.
    EXPECT_EQ(prefix + "classes must be a valid stage", refusalOf(StageId(), 4, 1, "class"));
}

TEST_F(ScoreSummaryStore, CancellationBeforeTheQueryThrows) {
    CancellationSource source;
    source.cancel();
    EXPECT_THROW(scoreSummary(store(), allCells(), classify, 4, 1, "class", source.token()),
                 CancelledError);
}

TEST_F(ScoreSummaryStore, TwentyThousandCellsSummarise) {
    timedGridSummary(20000);
}

// The budget: a million cells summarised in under 20 s.
// Run: --gtest_also_run_disabled_tests --gtest_filter=ScoreSummaryStore.DISABLED_Million*
TEST_F(ScoreSummaryStore, DISABLED_MillionCellsSummarisedWithinBudget) {
    const double seconds = timedGridSummary(1000000);
    std::cout << "scoreSummary of 1,000,000 cells: " << seconds << " s" << std::endl;
    EXPECT_LT(seconds, 20.0);
}
