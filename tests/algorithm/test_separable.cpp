// Requirements: UR-PIX-3, UR-QA-2, UR-IMG-11
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/geometry.hpp>

#include <detail/separable.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

using namespace slideio::processor;
using slideio::processor::detail::PassMode;
using slideio::processor::detail::SeparableFilter;

namespace {

constexpr int64_t kWidth = 40;
constexpr int64_t kHeight = 30;

// Filters the kWidth x kHeight tile of a Float32 plane holding value(x, y) over
// the tile grown by the kernel radii.
template <typename Value>
std::vector<double> applyTo(const SeparableFilter& filter, const Value& value) {
    const int64_t rx = filter.horizontalRadius();
    const int64_t ry = filter.verticalRadius();
    const Rect64 tile{0, 0, kWidth, kHeight};
    const Rect64 halo{-rx, -ry, kWidth + 2 * rx, kHeight + 2 * ry};
    std::vector<float> samples;
    for (int64_t y = 0; y < halo.height; ++y) {
        for (int64_t x = 0; x < halo.width; ++x) {
            samples.push_back(value(x, y));
        }
    }
    const BlockPlane plane{samples.data(), DataType::Float32,
                           halo.width * static_cast<int64_t>(sizeof(float)), 0};
    const BlockView input(halo.width, halo.height, Rect64{0, 0, halo.width, halo.height}, 0, &plane, 1);
    std::vector<double> out(static_cast<size_t>(kWidth * kHeight), -1.0);
    filter.apply(input, 0, halo, tile, out.data(), kWidth);
    return out;
}

// A repeatable pseudo-random plane.
std::vector<double> applyToNoise(const SeparableFilter& filter) {
    std::mt19937 random(7);
    return applyTo(filter, [&](int64_t, int64_t) { return static_cast<float>(random() % 100000) / 97.0f; });
}

void expectAllZero(const std::vector<double>& out, const char* label) {
    for (size_t i = 0; i < out.size(); ++i) {
        ASSERT_EQ(out[i], 0.0) << label << " at " << i;
    }
}

} // namespace

TEST(SeparableFilter, CentreSubtractingPassIsExactlyZeroOnAConstant) {
    const std::vector<double> second{1.0, -2.0, 1.0};
    const std::vector<double> gaussian{0.25, 0.5, 0.25};
    const auto constant = [](int64_t, int64_t) { return 123.456f; };
    expectAllZero(applyTo(SeparableFilter(second, gaussian, PassMode::CentreSubtracting, PassMode::Plain), constant),
                  "horizontal");
    expectAllZero(applyTo(SeparableFilter(gaussian, second, PassMode::Plain, PassMode::CentreSubtracting), constant),
                  "vertical");

    // {1, -2, 1} is exact either way. These weights sum to zero on paper only:
    // the plain sum leaves a residue, the centre-subtracting one none.
    const std::vector<double> rounding{1.0 / 3.0, 1.0 / 7.0, -(1.0 / 3.0 + 1.0 / 7.0)};
    ASSERT_NE(applyTo(SeparableFilter(rounding, {1.0}), constant).front(), 0.0);
    ASSERT_NE(applyTo(SeparableFilter({1.0}, rounding), constant).front(), 0.0);
    expectAllZero(applyTo(SeparableFilter(rounding, gaussian, PassMode::CentreSubtracting, PassMode::Plain), constant),
                  "horizontal, rounding weights");
    expectAllZero(applyTo(SeparableFilter(gaussian, rounding, PassMode::Plain, PassMode::CentreSubtracting), constant),
                  "vertical, rounding weights");
}

TEST(SeparableFilter, CentreSubtractingEqualsPlainUpToRounding) {
    const std::vector<double> second{1.0, -2.0, 1.0};
    const std::vector<double> gaussian{0.25, 0.5, 0.25};
    const std::vector<double> horizontalPlain = applyToNoise(SeparableFilter(second, gaussian));
    const std::vector<double> verticalPlain = applyToNoise(SeparableFilter(gaussian, second));
    const std::vector<double> horizontal =
        applyToNoise(SeparableFilter(second, gaussian, PassMode::CentreSubtracting, PassMode::Plain));
    const std::vector<double> vertical =
        applyToNoise(SeparableFilter(gaussian, second, PassMode::Plain, PassMode::CentreSubtracting));
    for (size_t i = 0; i < horizontal.size(); ++i) {
        ASSERT_NEAR(horizontal[i], horizontalPlain[i], 1e-9 * std::fabs(horizontalPlain[i])) << i;
        ASSERT_NEAR(vertical[i], verticalPlain[i], 1e-9 * std::fabs(verticalPlain[i])) << i;
    }
}

TEST(SeparableFilter, CentreSubtractingEqualsPlainUpToRoundingWithNonDyadicWeights) {
    // The weights above are dyadic and the samples floats, so both modes are
    // exact in double there. These round, and their terms may cancel, so the
    // tolerance is scaled to the samples rather than to the result.
    const std::vector<double> second{0.3, -0.6, 0.3};
    const std::vector<double> gaussian{0.25, 0.5, 0.25};
    double largest = 0.0;
    for (const double sample : applyToNoise(SeparableFilter({1.0}, {1.0}))) {
        largest = std::max(largest, std::fabs(sample));
    }
    ASSERT_GT(largest, 0.0);
    const std::vector<double> horizontalPlain = applyToNoise(SeparableFilter(second, gaussian));
    const std::vector<double> verticalPlain = applyToNoise(SeparableFilter(gaussian, second));
    const std::vector<double> horizontal =
        applyToNoise(SeparableFilter(second, gaussian, PassMode::CentreSubtracting, PassMode::Plain));
    const std::vector<double> vertical =
        applyToNoise(SeparableFilter(gaussian, second, PassMode::Plain, PassMode::CentreSubtracting));
    for (size_t i = 0; i < horizontal.size(); ++i) {
        ASSERT_NEAR(horizontal[i], horizontalPlain[i], 1e-9 * largest) << i;
        ASSERT_NEAR(vertical[i], verticalPlain[i], 1e-9 * largest) << i;
    }
    EXPECT_NE(horizontal, horizontalPlain);
    EXPECT_NE(vertical, verticalPlain);
}

TEST(SeparableFilter, DefaultModeIsPlain) {
    const std::vector<double> horizontal{0.1, 0.2, -0.6, 0.2, 0.1};
    const std::vector<double> vertical{0.3, 0.4, 0.3};
    const std::vector<double> byDefault = applyToNoise(SeparableFilter(horizontal, vertical));
    const std::vector<double> plain =
        applyToNoise(SeparableFilter(horizontal, vertical, PassMode::Plain, PassMode::Plain));
    ASSERT_EQ(byDefault.size(), plain.size());
    EXPECT_EQ(std::memcmp(byDefault.data(), plain.data(), plain.size() * sizeof(double)), 0);
}
