// Requirements: UR-SEG-12
#include <detail/labelled_distance.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace {

using slideio::processor::detail::labelledDistance;

constexpr const char* kName = "test.labelled_distance";

struct Result {
    std::vector<float> distance;
    std::vector<int64_t> label;
};

Result run(const std::vector<int64_t>& seeds, int64_t width, int64_t height, int32_t maximum) {
    Result result;
    const size_t count = static_cast<size_t>(width * height);
    result.distance.assign(count, -1.0f);
    result.label.assign(count, -2);
    labelledDistance(kName, seeds.data(), width, width, height, maximum, result.distance.data(),
                     result.label.data());
    return result;
}

// Every seed pixel scanned for every pixel: the least squared distance, ties to the
// seed pixel with the smaller column, then the smaller row.
Result bruteForce(const std::vector<int64_t>& seeds, int64_t width, int64_t height, int32_t maximum) {
    Result result;
    const int64_t cap = static_cast<int64_t>(maximum) * maximum;
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            int64_t best = -1;
            int64_t bestColumn = 0;
            int64_t bestRow = 0;
            int64_t bestLabel = -1;
            for (int64_t sy = 0; sy < height; ++sy) {
                for (int64_t sx = 0; sx < width; ++sx) {
                    const int64_t entry = seeds[static_cast<size_t>(sy * width + sx)];
                    if (entry == -1) {
                        continue;
                    }
                    const int64_t squared = (sx - x) * (sx - x) + (sy - y) * (sy - y);
                    const bool better =
                        best < 0 || squared < best ||
                        (squared == best && (sx < bestColumn || (sx == bestColumn && sy < bestRow)));
                    if (better) {
                        best = squared;
                        bestColumn = sx;
                        bestRow = sy;
                        bestLabel = entry;
                    }
                }
            }
            if (best >= 0 && best <= cap) {
                result.distance.push_back(static_cast<float>(std::sqrt(static_cast<double>(best))));
                result.label.push_back(bestLabel);
            } else {
                result.distance.push_back(static_cast<float>(maximum));
                result.label.push_back(-1);
            }
        }
    }
    return result;
}

} // namespace

TEST(LabelledDistance, MatchesBruteForceOnRandomSeeds) {
    const int64_t width = 64;
    const int64_t height = 48;
    const int32_t maximum = 12;
    // Several draws, so that equal distances to seeds of different labels occur.
    for (uint32_t draw = 0; draw < 20; ++draw) {
        std::mt19937 random(1234u + draw);
        std::uniform_int_distribution<int64_t> column(0, width - 1);
        std::uniform_int_distribution<int64_t> row(0, height - 1);
        std::uniform_int_distribution<int64_t> label(0, 4);
        std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
        for (int i = 0; i < 40; ++i) {
            const int64_t y = row(random);
            const int64_t x = column(random);
            seeds[static_cast<size_t>(y * width + x)] = label(random);
        }
        const Result actual = run(seeds, width, height, maximum);
        const Result expected = bruteForce(seeds, width, height, maximum);
        for (size_t i = 0; i < seeds.size(); ++i) {
            ASSERT_NEAR(actual.distance[i], expected.distance[i], 1e-5) << "draw " << draw << " pixel " << i;
            ASSERT_EQ(actual.label[i], expected.label[i]) << "draw " << draw << " pixel " << i;
        }
    }
}

TEST(LabelledDistance, BeyondMaximumIsUnlabelled) {
    const int64_t width = 15;
    const int64_t height = 11;
    const int32_t maximum = 3;
    const int64_t sx = 7;
    const int64_t sy = 5;
    std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
    seeds[static_cast<size_t>(sy * width + sx)] = 42;
    const Result actual = run(seeds, width, height, maximum);
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const size_t i = static_cast<size_t>(y * width + x);
            const int64_t squared = (x - sx) * (x - sx) + (y - sy) * (y - sy);
            if (squared > static_cast<int64_t>(maximum) * maximum) {
                EXPECT_EQ(actual.label[i], -1) << x << "," << y;
                EXPECT_EQ(actual.distance[i], 3.0f) << x << "," << y;
            } else {
                EXPECT_EQ(actual.label[i], 42) << x << "," << y;
                EXPECT_EQ(actual.distance[i], static_cast<float>(std::sqrt(static_cast<double>(squared))))
                    << x << "," << y;
            }
        }
    }
}

TEST(LabelledDistance, TiesGoToTheSmallerColumnThenRow) {
    const int64_t width = 11;
    const int64_t height = 11;
    {
        // Seeds at (2,5) and (8,5): every pixel of column 5 is as far from either.
        std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
        seeds[static_cast<size_t>(5 * width + 2)] = 7;
        seeds[static_cast<size_t>(5 * width + 8)] = 3;
        const Result actual = run(seeds, width, height, 20);
        for (int64_t y = 0; y < height; ++y) {
            EXPECT_EQ(actual.label[static_cast<size_t>(y * width + 5)], 7) << "row " << y;
        }
    }
    {
        // Seeds at (5,2) and (5,8): every pixel of row 5 is as far from either.
        std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
        seeds[static_cast<size_t>(2 * width + 5)] = 9;
        seeds[static_cast<size_t>(8 * width + 5)] = 1;
        const Result actual = run(seeds, width, height, 20);
        for (int64_t x = 0; x < width; ++x) {
            EXPECT_EQ(actual.label[static_cast<size_t>(5 * width + x)], 9) << "column " << x;
        }
    }
}

TEST(LabelledDistance, SeedsKeepTheirOwnLabel) {
    const int64_t width = 8;
    const int64_t height = 6;
    std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
    // Two labels side by side, a 2x2 block each.
    for (int64_t y = 2; y < 4; ++y) {
        for (int64_t x = 2; x < 4; ++x) {
            seeds[static_cast<size_t>(y * width + x)] = 100;
            seeds[static_cast<size_t>(y * width + x + 2)] = 200;
        }
    }
    const Result actual = run(seeds, width, height, 5);
    for (size_t i = 0; i < seeds.size(); ++i) {
        if (seeds[i] != -1) {
            EXPECT_EQ(actual.label[i], seeds[i]) << "pixel " << i;
            EXPECT_EQ(actual.distance[i], 0.0f) << "pixel " << i;
        }
    }
}

TEST(LabelledDistance, UniqueLabelsMatchBruteForce) {
    // A label per seed pixel, so the choice between equally near seeds shows.
    const int64_t width = 64;
    const int64_t height = 48;
    std::mt19937 random(98765u);
    std::uniform_int_distribution<int64_t> column(0, width - 1);
    std::uniform_int_distribution<int64_t> row(0, height - 1);
    std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
    for (int i = 0; i < 120; ++i) {
        const int64_t y = row(random);
        const int64_t x = column(random);
        seeds[static_cast<size_t>(y * width + x)] = y * width + x;
    }
    for (int32_t maximum : {1, 2, 3, 5, 12, 40}) {
        const Result actual = run(seeds, width, height, maximum);
        const Result expected = bruteForce(seeds, width, height, maximum);
        for (size_t i = 0; i < seeds.size(); ++i) {
            ASSERT_NEAR(actual.distance[i], expected.distance[i], 1e-5) << "maximum " << maximum << " pixel " << i;
            ASSERT_EQ(actual.label[i], expected.label[i]) << "maximum " << maximum << " pixel " << i;
        }
    }
}

TEST(LabelledDistance, ThreeTiedColumnsGoToTheSmallest) {
    // Pixel (5,5) is 3 from (2,5), (5,2), (5,8) and (8,5). On row 5 the columns
    // 2, 5 and 8 meet at x = 5, so column 5 leaves the envelope on equality and
    // column 2 takes the pixel.
    const int64_t width = 11;
    const int64_t height = 11;
    std::vector<int64_t> seeds(static_cast<size_t>(width * height), -1);
    seeds[static_cast<size_t>(5 * width + 2)] = 1;
    seeds[static_cast<size_t>(2 * width + 5)] = 2;
    seeds[static_cast<size_t>(8 * width + 5)] = 3;
    seeds[static_cast<size_t>(5 * width + 8)] = 4;
    const Result actual = run(seeds, width, height, 20);
    EXPECT_EQ(actual.label[static_cast<size_t>(5 * width + 5)], 1);
    EXPECT_EQ(actual.distance[static_cast<size_t>(5 * width + 5)], 3.0f);
    const Result expected = bruteForce(seeds, width, height, 20);
    EXPECT_EQ(actual.label, expected.label);
}

TEST(LabelledDistance, PaddedStrideMatchesDense) {
    const int64_t width = 23;
    const int64_t height = 17;
    const int64_t stride = width + 9;
    const int32_t maximum = 6;
    std::mt19937 random(4242u);
    std::uniform_int_distribution<int64_t> column(0, width - 1);
    std::uniform_int_distribution<int64_t> row(0, height - 1);
    std::vector<int64_t> dense(static_cast<size_t>(width * height), -1);
    for (int i = 0; i < 15; ++i) {
        const int64_t y = row(random);
        const int64_t x = column(random);
        dense[static_cast<size_t>(y * width + x)] = y * width + x;
    }
    // The padding holds seeds of its own, which must not be read.
    std::vector<int64_t> padded(static_cast<size_t>(stride * height), 777);
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            padded[static_cast<size_t>(y * stride + x)] = dense[static_cast<size_t>(y * width + x)];
        }
    }
    const Result expected = run(dense, width, height, maximum);
    const size_t count = static_cast<size_t>(width * height);
    std::vector<float> distance(count, -1.0f);
    std::vector<int64_t> label(count, -2);
    labelledDistance(kName, padded.data(), stride, width, height, maximum, distance.data(), label.data());
    EXPECT_EQ(distance, expected.distance);
    EXPECT_EQ(label, expected.label);
}
