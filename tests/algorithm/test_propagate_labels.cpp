// Requirements: UR-SEG-16
#include <detail/propagate_labels.hpp>

#include <slideio/processor/core/error.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using slideio::processor::InvalidArgumentError;
using slideio::processor::detail::propagateLabels;

constexpr const char* kName = "test.propagate_labels";
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// The rasters of one call: no seed, nothing blocked and a plane of 0 to begin with.
struct Input {
    Input(int64_t w, int64_t h)
        : width(w), height(h), seeds(static_cast<size_t>(w * h), -1), blocked(static_cast<size_t>(w * h), 0),
          plane(static_cast<size_t>(w * h), 0.0) {}

    size_t at(int64_t x, int64_t y) const { return static_cast<size_t>(y * width + x); }

    int64_t width;
    int64_t height;
    std::vector<int64_t> seeds;
    std::vector<uint8_t> blocked;
    std::vector<double> plane;
};

std::vector<int64_t> run(const Input& input, double weight, double ceiling, double maximum) {
    std::vector<int64_t> labels(input.seeds.size(), -2);
    propagateLabels(kName, input.seeds.data(), input.blocked.data(), input.plane.data(), input.width,
                    input.height, weight, ceiling, maximum, labels.data());
    return labels;
}

// In each pass every pixel but the seeds takes, from scratch, the least (cost, anchor)
// pair its 8 neighbours offered in the previous pass, until a pass changes nothing.
// No pair is kept from an earlier pass: a pixel's pair may improve after a neighbour
// has used it, and in floating point a stale offer can tie with the final one.
std::vector<int64_t> referenceLabels(const Input& input, double weight, double ceiling, double maximum) {
    const size_t count = input.seeds.size();
    std::vector<double> cost(count, kInfinity);
    std::vector<int64_t> anchor(count, -1);
    for (size_t i = 0; i < count; ++i) {
        if (input.seeds[i] != -1) {
            cost[i] = 0.0;
            anchor[i] = input.seeds[i];
        }
    }
    std::vector<double> nextCost = cost;
    std::vector<int64_t> nextAnchor = anchor;
    bool changed = true;
    while (changed) {
        for (int64_t y = 0; y < input.height; ++y) {
            for (int64_t x = 0; x < input.width; ++x) {
                const size_t q = input.at(x, y);
                if (input.seeds[q] != -1 || input.blocked[q] != 0 || !std::isfinite(input.plane[q])) {
                    continue; // a seed's pair, or none, for good
                }
                double bestCost = kInfinity;
                int64_t bestAnchor = -1;
                for (int64_t ny = std::max<int64_t>(y - 1, 0); ny <= std::min(y + 1, input.height - 1); ++ny) {
                    for (int64_t nx = std::max<int64_t>(x - 1, 0); nx <= std::min(x + 1, input.width - 1); ++nx) {
                        const size_t p = input.at(nx, ny);
                        if (p == q || anchor[p] == -1) {
                            continue;
                        }
                        const double dd = nx != x && ny != y ? std::sqrt(2.0) : 1.0;
                        // Out of a seed a step costs its length, whatever the seed's sample.
                        // A sample above the ceiling counts as the ceiling, in the cost only.
                        const double di = weight > 0.0 && input.seeds[p] == -1 && std::isfinite(input.plane[p])
                                              ? std::min(input.plane[q], ceiling) - std::min(input.plane[p], ceiling)
                                              : 0.0;
                        const double candidate =
                            cost[p] + std::sqrt(dd * dd + (weight * di) * (weight * di));
                        if (candidate <= maximum &&
                            (candidate < bestCost || (candidate == bestCost && anchor[p] < bestAnchor))) {
                            bestCost = candidate;
                            bestAnchor = anchor[p];
                        }
                    }
                }
                nextCost[q] = bestCost;
                nextAnchor[q] = bestAnchor;
            }
        }
        changed = nextCost != cost || nextAnchor != anchor;
        cost.swap(nextCost);
        anchor.swap(nextAnchor);
    }
    return anchor;
}

void expectRefused(int64_t width, int64_t height, double weight, double ceiling, double maximum) {
    const Input input(4, 4);
    std::vector<int64_t> labels(input.seeds.size(), -2);
    try {
        propagateLabels(kName, input.seeds.data(), input.blocked.data(), input.plane.data(), width, height,
                        weight, ceiling, maximum, labels.data());
        ADD_FAILURE() << width << "x" << height << " weight " << weight << " ceiling " << ceiling << " maximum "
                      << maximum << " was accepted";
    } catch (const InvalidArgumentError& error) {
        EXPECT_EQ(std::string(error.what()).rfind(std::string(kName) + ": ", 0), 0u) << error.what();
    }
}

} // namespace

TEST(PropagateLabels, WeightZeroIsTheOctagonalDistance) {
    Input input(21, 21);
    input.seeds[input.at(10, 10)] = 42;
    const std::vector<int64_t> actual = run(input, 0.0, kInfinity, 6.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const int64_t dx = std::abs(x - 10);
            const int64_t dy = std::abs(y - 10);
            const double distance = static_cast<double>(std::max(dx, dy)) +
                                    (std::sqrt(2.0) - 1.0) * static_cast<double>(std::min(dx, dy));
            EXPECT_EQ(actual[input.at(x, y)], distance <= 6.0 + 1e-9 ? 42 : -1) << x << "," << y;
        }
    }
}

TEST(PropagateLabels, MatchesTheBruteForceReference) {
    for (uint32_t draw = 0; draw < 30; ++draw) {
        std::mt19937 random(1234u + draw);
        std::uniform_int_distribution<int64_t> coordinate(0, 23);
        std::uniform_int_distribution<int> seedCount(1, 6);
        std::uniform_int_distribution<int64_t> anchor(0, 1000);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        Input input(24, 24);
        for (size_t i = 0; i < input.seeds.size(); ++i) {
            input.blocked[i] = unit(random) < 0.1 ? 1 : 0;
            input.plane[i] = unit(random);
        }
        const int seeds = seedCount(random);
        for (int i = 0; i < seeds; ++i) {
            const int64_t x = coordinate(random);
            const int64_t y = coordinate(random);
            input.seeds[input.at(x, y)] = anchor(random);
        }
        for (double weight : {0.0, 2.0, 8.0}) {
            for (double maximum : {5.0, 9.0}) {
                const std::vector<int64_t> actual = run(input, weight, kInfinity, maximum);
                const std::vector<int64_t> expected = referenceLabels(input, weight, kInfinity, maximum);
                for (size_t i = 0; i < actual.size(); ++i) {
                    ASSERT_EQ(actual[i], expected[i]) << "draw " << draw << " weight " << weight << " maximum "
                                                      << maximum << " pixel " << i;
                }
            }
        }
    }
}

TEST(PropagateLabels, TiesGoToTheSmallerAnchor) {
    // Seeds at (6,5) and (14,5): every pixel of column 10 costs the same from either.
    for (const bool smallerLeft : {false, true}) {
        const int64_t left = smallerLeft ? 3 : 7;
        const int64_t right = smallerLeft ? 7 : 3;
        Input input(21, 11);
        input.seeds[input.at(6, 5)] = left;
        input.seeds[input.at(14, 5)] = right;
        const std::vector<int64_t> actual = run(input, 1.0, kInfinity, 8.0);
        for (int64_t y = 0; y < input.height; ++y) {
            EXPECT_EQ(actual[input.at(10, y)], 3) << "row " << y;
        }
        EXPECT_EQ(actual[input.at(9, 5)], left);
        EXPECT_EQ(actual[input.at(11, 5)], right);
    }
}

TEST(PropagateLabels, NonFinitePlaneBlocksNonSeeds) {
    // Column 6, NaN and +inf in turn, cuts the raster in two.
    Input input(13, 7);
    input.seeds[input.at(3, 3)] = 5;
    for (int64_t y = 0; y < input.height; ++y) {
        input.plane[input.at(6, y)] = y % 2 == 0 ? kNaN : kInfinity;
    }
    const std::vector<int64_t> actual = run(input, 1.0, kInfinity, 30.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            EXPECT_EQ(actual[input.at(x, y)], x < 6 ? 5 : -1) << x << "," << y;
        }
    }
    EXPECT_EQ(actual, referenceLabels(input, 1.0, kInfinity, 30.0));
}

TEST(PropagateLabels, NaNOnASeedCostsTheStep) {
    // A maximum of 1 admits only side steps that cost their length.
    Input input(7, 7);
    const size_t seed = input.at(3, 3);
    input.seeds[seed] = 9;
    const std::vector<int64_t> equalSample = run(input, 100.0, kInfinity, 1.0);
    input.plane[seed] = kNaN;
    const std::vector<int64_t> actual = run(input, 100.0, kInfinity, 1.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const bool within = std::abs(x - 3) + std::abs(y - 3) <= 1;
            EXPECT_EQ(actual[input.at(x, y)], within ? 9 : -1) << x << "," << y;
        }
    }
    EXPECT_EQ(actual, equalSample);
    // Nor does a finite sample that differs: a seed's own sample is not compared.
    input.plane[seed] = 1.0;
    EXPECT_EQ(run(input, 100.0, kInfinity, 1.0), equalSample);
}

TEST(PropagateLabels, SeedStepCostsItsLength) {
    // The seed's sample is 1000 above its neighbours'. A maximum of 1.5 admits one
    // step, a side one (1) or a diagonal one (sqrt 2), when it costs its length.
    Input input(7, 7);
    input.seeds[input.at(3, 3)] = 9;
    input.plane[input.at(3, 3)] = 1000.0;
    const std::vector<int64_t> actual = run(input, 1.0, kInfinity, 1.5);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const bool within = std::abs(x - 3) <= 1 && std::abs(y - 3) <= 1;
            EXPECT_EQ(actual[input.at(x, y)], within ? 9 : -1) << x << "," << y;
        }
    }
    EXPECT_EQ(actual, referenceLabels(input, 1.0, kInfinity, 1.5));
}

TEST(PropagateLabels, ASeedOnABlockedPixelGrows) {
    // The seed's pixel is blocked, and so is the one to its right, which is no seed.
    Input input(5, 5);
    input.seeds[input.at(2, 2)] = 4;
    input.blocked[input.at(2, 2)] = 1;
    input.blocked[input.at(3, 2)] = 1;
    const std::vector<int64_t> actual = run(input, 1.0, kInfinity, 1.5);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const bool within = std::abs(x - 2) <= 1 && std::abs(y - 2) <= 1 && !(x == 3 && y == 2);
            EXPECT_EQ(actual[input.at(x, y)], within ? 4 : -1) << x << "," << y;
        }
    }
}

TEST(PropagateLabels, WeightZeroIgnoresADifferenceThatOverflows) {
    // The seed and its 8 neighbours are at 1e308, the rest at -1e308, so the second
    // step out is the one whose difference overflows.
    Input input(7, 7);
    input.seeds[input.at(3, 3)] = 9;
    const std::vector<int64_t> flat = run(input, 0.0, kInfinity, 2.0);
    std::fill(input.plane.begin(), input.plane.end(), -1e308);
    for (int64_t y = 2; y <= 4; ++y) {
        for (int64_t x = 2; x <= 4; ++x) {
            input.plane[input.at(x, y)] = 1e308;
        }
    }
    EXPECT_EQ(run(input, 0.0, kInfinity, 2.0), flat);
    // With any weight the infinite step is above every maximum.
    const std::vector<int64_t> weighted = run(input, 1.0, kInfinity, 2.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const bool within = std::abs(x - 3) <= 1 && std::abs(y - 3) <= 1;
            EXPECT_EQ(weighted[input.at(x, y)], within ? 9 : -1) << x << "," << y;
        }
    }
}

TEST(PropagateLabels, CapIsOnPathCost) {
    // The plane steps from 0 to 1 between columns 9 and 10; with weight 4 a side step
    // over it costs sqrt(17), about 4.12.
    Input input(21, 11);
    input.seeds[input.at(8, 5)] = 1;
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 10; x < input.width; ++x) {
            input.plane[input.at(x, y)] = 1.0;
        }
    }
    const std::vector<int64_t> actual = run(input, 4.0, kInfinity, 6.0);
    EXPECT_EQ(actual[input.at(2, 5)], 1); // 6 away, on the seed's side
    EXPECT_EQ(actual[input.at(10, 5)], 1); // costs 5.12
    for (int64_t x = 11; x <= 14; ++x) { // 3 to 6 away, costing 6.12 and more
        EXPECT_EQ(actual[input.at(x, 5)], -1) << "column " << x;
    }
    // Without the weight the same pixels are within the maximum.
    EXPECT_EQ(run(input, 0.0, kInfinity, 6.0)[input.at(14, 5)], 1);
}

TEST(PropagateLabels, RefusesBadArguments) {
    expectRefused(4, 4, -1.0, kInfinity, 5.0);
    expectRefused(4, 4, kNaN, kInfinity, 5.0);
    expectRefused(4, 4, kInfinity, kInfinity, 5.0);
    expectRefused(4, 4, 1.0, kInfinity, 0.0);
    expectRefused(4, 4, 1.0, kInfinity, -1.0);
    expectRefused(4, 4, 1.0, kInfinity, kNaN);
    expectRefused(4, 4, 1.0, kInfinity, kInfinity);
    expectRefused(0, 4, 1.0, kInfinity, 5.0);
    expectRefused(4, 0, 1.0, kInfinity, 5.0);
}

TEST(PropagateLabels, CeilingMatchesTheBruteForceReference) {
    // Samples uniform on [0, 1), so these ceilings clamp every sample, most, some and none.
    for (uint32_t draw = 0; draw < 10; ++draw) {
        std::mt19937 random(4321u + draw);
        std::uniform_int_distribution<int64_t> coordinate(0, 23);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        Input input(24, 24);
        for (size_t i = 0; i < input.seeds.size(); ++i) {
            input.blocked[i] = unit(random) < 0.1 ? 1 : 0;
            input.plane[i] = unit(random);
        }
        for (int64_t anchor = 0; anchor < 4; ++anchor) {
            const int64_t x = coordinate(random);
            const int64_t y = coordinate(random);
            input.seeds[input.at(x, y)] = anchor;
        }
        for (const double ceiling : {-1.0, 0.25, 0.75, 2.0}) {
            EXPECT_EQ(run(input, 8.0, ceiling, 9.0), referenceLabels(input, 8.0, ceiling, 9.0))
                << "draw " << draw << " ceiling " << ceiling;
        }
    }
}

TEST(PropagateLabels, CeilingClampsDenseStain) {
    // A soft-edged dark seed: 1000 on it, 500 and 200 on the squares around it, 1 beyond.
    Input input(15, 15);
    Input flat(15, 15);
    input.seeds[input.at(7, 7)] = 9;
    flat.seeds[flat.at(7, 7)] = 9;
    std::fill(flat.plane.begin(), flat.plane.end(), 1.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const int64_t ring = std::max(std::abs(x - 7), std::abs(y - 7));
            input.plane[input.at(x, y)] = ring == 0 ? 1000.0 : ring == 1 ? 500.0 : ring == 2 ? 200.0 : 1.0;
        }
    }
    // Clamped at 1 every sample is 1, so each step costs its length: the octagonal
    // distance from the seed, at most 6.
    const std::vector<int64_t> clamped = run(input, 1.0, 1.0, 6.0);
    // Unclamped, the step out of the seed costs its length, 1 or sqrt(2), so the 8
    // pixels at 500 are labelled. Every step from one of them to a pixel at 200 costs
    // at least sqrt(1 + 300^2), about 300, far above 6, and nothing at 1 touches them:
    // the labels are the 3 x 3 square.
    const std::vector<int64_t> unclamped = run(input, 1.0, kInfinity, 6.0);
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            const int64_t dx = std::abs(x - 7);
            const int64_t dy = std::abs(y - 7);
            const double distance = static_cast<double>(std::max(dx, dy)) +
                                    (std::sqrt(2.0) - 1.0) * static_cast<double>(std::min(dx, dy));
            EXPECT_EQ(clamped[input.at(x, y)], distance <= 6.0 + 1e-9 ? 9 : -1) << x << "," << y;
            EXPECT_EQ(unclamped[input.at(x, y)], std::max(dx, dy) <= 1 ? 9 : -1) << x << "," << y;
        }
    }
    EXPECT_EQ(clamped, run(flat, 1.0, kInfinity, 6.0));
    EXPECT_EQ(clamped, referenceLabels(input, 1.0, 1.0, 6.0));
    EXPECT_EQ(unclamped, referenceLabels(input, 1.0, kInfinity, 6.0));
}

TEST(PropagateLabels, CeilingLeavesPalenessCharged) {
    // One row, cytoplasm at 1 with a dense pixel (50) and then a pale one (0), ceiling 1.
    // Weight 4, from the seed at 0: columns 1 to 4 cost 1 to 4, the dense column 3 its
    // length alone; the step into the pale column 5 costs sqrt(1 + 4^2), about 4.12, to
    // 8.12, and the one out of it as much again, to 12.25.
    Input input(9, 1);
    input.seeds[0] = 9;
    std::fill(input.plane.begin(), input.plane.end(), 1.0);
    input.plane[3] = 50.0;
    input.plane[5] = 0.0;
    EXPECT_EQ(run(input, 4.0, 1.0, 8.0), (std::vector<int64_t>{9, 9, 9, 9, 9, -1, -1, -1, -1}));
    EXPECT_EQ(run(input, 4.0, 1.0, 9.0), (std::vector<int64_t>{9, 9, 9, 9, 9, 9, -1, -1, -1}));
    EXPECT_EQ(run(input, 4.0, 1.0, 13.0), (std::vector<int64_t>{9, 9, 9, 9, 9, 9, 9, -1, -1}));
}

TEST(PropagateLabels, CeilingBelowEverySampleIsWeightZero) {
    // Every sample, 1 to 9, counts as the ceiling, so no step sees a difference.
    Input input(15, 15);
    input.seeds[input.at(4, 7)] = 3;
    input.seeds[input.at(11, 6)] = 8;
    for (int64_t y = 0; y < input.height; ++y) {
        for (int64_t x = 0; x < input.width; ++x) {
            input.plane[input.at(x, y)] = static_cast<double>(1 + (x * 5 + y * 7) % 9);
        }
    }
    const std::vector<int64_t> unweighted = run(input, 0.0, kInfinity, 6.0);
    EXPECT_EQ(run(input, 8.0, 0.0, 6.0), unweighted);
    // Without the ceiling the pattern does cost, and at weight 0 a ceiling does nothing.
    EXPECT_NE(run(input, 8.0, kInfinity, 6.0), unweighted);
    EXPECT_EQ(run(input, 0.0, 5.0, 6.0), unweighted);
}

TEST(PropagateLabels, CeilingRefusesNaNAndMinusInfinity) {
    expectRefused(4, 4, 1.0, kNaN, 5.0);
    expectRefused(4, 4, 1.0, -kInfinity, 5.0);
    const Input input(4, 4);
    for (const double ceiling : {-3.0, 0.0, 3.0, kInfinity}) {
        EXPECT_NO_THROW(run(input, 1.0, ceiling, 5.0)) << ceiling;
    }
}
