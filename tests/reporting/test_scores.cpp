// Requirements: UR-CLS-2
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/reporting/reporting.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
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
                                                {100, 3.0}, {101, 4.0}, {330, 4.0},
                                                {331, 5.0}, {660, 5.0}, {661, 6.0}};
    for (const auto& [positive, allred] : cases)
        EXPECT_DOUBLE_EQ(allred, four(1000 - positive, positive, 0, 0).allred()) << positive;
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
