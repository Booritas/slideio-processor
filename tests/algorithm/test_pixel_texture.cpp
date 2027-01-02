// Requirements: UR-SEG-20, UR-ALG-6, UR-QA-2
#include <slideio/processor/algorithm/measure/measure_texture.hpp>
#include <slideio/processor/algorithm/pixel/texture.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/detail/texture_kernels.hpp>
#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;
namespace tk = slideio::processor::detail::texture;

namespace {

constexpr const char* kName = "pixel.texture";
constexpr const char* kDefaultFeatures =
    "haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,"
    "localStdDev";
constexpr const char* kAllFeatures = "haralick,lbp,entropy,localStdDev";
constexpr int64_t kWidth = 48;
constexpr int64_t kHeight = 40;
// Half the window of 15 pixels the tests use.
constexpr int64_t kRadius = 7;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

using Sample = std::function<double(int64_t x, int64_t y)>;

std::shared_ptr<slideio::Scene> sceneOf(const Sample& sample,
                                        slideio::DataType type = slideio::DataType::DT_Float32,
                                        int64_t width = kWidth, int64_t height = kHeight) {
    return ts::makeSyntheticScene({{width, height, 0, 0}}, {type},
                                  [sample](int, int64_t x, int64_t y) { return sample(x, y); });
}

ts::Image run(const std::shared_ptr<slideio::Scene>& scene, const PixelTextureParameters& parameters,
              int32_t tileSize = 16) {
    PipelineSpec spec;
    spec.operation(kName, makePixelTexture(parameters)->parameters());
    return ts::runEager(scene, spec, tileSize, 4);
}

// Whether the window of 15 pixels around (x, y) lies in the level.
bool isWhole(int64_t x, int64_t y) {
    return x >= kRadius && y >= kRadius && x < kWidth - kRadius && y < kHeight - kRadius;
}

double checkerboard(int64_t x, int64_t y) {
    return static_cast<double>((x + y) % 2);
}

// The Shannon entropy in bits of the level counts.
double entropyOf(const std::vector<int>& counts) {
    double total = 0.0;
    for (const int count : counts) {
        total += count;
    }
    double entropy = 0.0;
    for (const int count : counts) {
        entropy -= count / total * std::log2(count / total);
    }
    return entropy;
}

// Keeps the measurements asserted, by name; for a run over one object.
class RecordingAnnotationSink : public AnnotationSink {
public:
    void assertLabel(ObjectId, LabelId) override { ADD_FAILURE() << "a label was asserted"; }
    void assertMeasurement(ObjectId, const char* name, double value, MeasurementUnit) override {
        std::lock_guard<std::mutex> lock(mutex_);
        EXPECT_TRUE(values.emplace(name, value).second) << name << " asserted twice";
    }
    void flush() override {}
    int64_t assertedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(values.size());
    }

    std::map<std::string, double> values;

private:
    mutable std::mutex mutex_;
};

// What measure.texture records, by name, on the one object of the scene: the
// square of @p side pixels with its top-left pixel at (left, top).
std::map<std::string, double> measureSquare(const std::shared_ptr<slideio::Scene>& scene,
                                            const MeasureTextureParameters& parameters, int64_t left, int64_t top,
                                            int64_t side) {
    ts::AnchorSource objects([=](int64_t x, int64_t y) {
        const bool inside = x >= left && x < left + side && y >= top && y < top + side;
        return inside ? (top << 31) | left : int64_t{-1};
    });
    PipelineSpec spec;
    spec.operation("measure.texture", makeMeasureTexture(parameters)->parameters());
    const Configuration config =
        ConfigurationBuilder().tileSize(64, 64).tileSizeFromSlide(false).workerCount(4).build();
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, config, spec);
    pipeline.auxiliaryRaster("cells", &objects, LayerId(5)).annotationSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return std::move(sink.values);
}

// The message of the InvalidArgumentError @p call throws; empty for none.
std::string refusal(const std::function<void()>& call) {
    try {
        call();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return std::string();
}

// ---------------------------------------------------------------------------
// The per-pixel reference: every figure of a pixel from the definition, by
// gathering its clipped window afresh. Nothing slides and nothing is shared
// between pixels. Of the operation's kernels it uses the statistics of a
// matrix and the bins of the patterns, which test_measure_texture.cpp proves.

struct Reference {
    Sample sample; // NaN where there is none
    int64_t width;
    int64_t height;
    int32_t levels;
    double lo;
    double hi;
    int64_t windowPx;
    std::vector<int64_t> distances;
};

// A pixel's window clipped to the level: columns left to right - 1, rows top to
// bottom - 1.
struct ReferenceWindow {
    int64_t left;
    int64_t top;
    int64_t right;
    int64_t bottom;

    bool contains(int64_t x, int64_t y) const { return x >= left && x < right && y >= top && y < bottom; }
};

ReferenceWindow referenceWindow(const Reference& r, int64_t x, int64_t y) {
    const int64_t radius = r.windowPx / 2;
    return {std::max<int64_t>(0, x - radius), std::max<int64_t>(0, y - radius), std::min(r.width, x + radius + 1),
            std::min(r.height, y + radius + 1)};
}

// The samples of the window, without the NaN ones.
std::vector<double> referenceSamples(const Reference& r, const ReferenceWindow& window) {
    std::vector<double> samples;
    for (int64_t y = window.top; y < window.bottom; ++y) {
        for (int64_t x = window.left; x < window.right; ++x) {
            const double v = r.sample(x, y);
            if (!std::isnan(v)) {
                samples.push_back(v);
            }
        }
    }
    return samples;
}

size_t referenceLevel(const Reference& r, double v) {
    return static_cast<size_t>(std::clamp(std::floor((v - r.lo) * r.levels / (r.hi - r.lo)), 0.0, r.levels - 1.0));
}

// The probabilities of the symmetric co-occurrence matrix of the offset
// (dx, dy); empty when the window holds no such pair.
std::vector<double> referenceMatrix(const Reference& r, const ReferenceWindow& window, int64_t dx, int64_t dy) {
    const auto levels = static_cast<size_t>(r.levels);
    std::vector<double> matrix(levels * levels, 0.0);
    double entries = 0.0;
    for (int64_t y = window.top; y < window.bottom; ++y) {
        for (int64_t x = window.left; x < window.right; ++x) {
            if (!window.contains(x + dx, y + dy)) {
                continue;
            }
            const double a = r.sample(x, y);
            const double b = r.sample(x + dx, y + dy);
            if (std::isnan(a) || std::isnan(b)) {
                continue;
            }
            matrix[referenceLevel(r, a) * levels + referenceLevel(r, b)] += 1.0;
            matrix[referenceLevel(r, b) * levels + referenceLevel(r, a)] += 1.0;
            entries += 2.0;
        }
    }
    if (entries == 0.0) {
        return {};
    }
    for (double& cell : matrix) {
        cell /= entries;
    }
    return matrix;
}

// The thirteen statistics at one distance, each the mean over the four
// directions where it is finite; NaN where it is in none.
std::vector<double> referenceHaralick(const Reference& r, const ReferenceWindow& window, int64_t distance) {
    const std::vector<std::pair<int64_t, int64_t>> offsets = {
        {distance, 0}, {distance, distance}, {0, distance}, {-distance, distance}};
    std::vector<double> totals(tk::kStatisticNames.size(), 0.0);
    std::vector<int> directions(totals.size(), 0);
    for (const auto& offset : offsets) {
        const std::vector<double> matrix = referenceMatrix(r, window, offset.first, offset.second);
        if (matrix.empty()) {
            continue;
        }
        tk::StatisticsScratch scratch;
        const tk::Statistics statistics = tk::statisticsOf(matrix.data(), r.levels, scratch);
        for (size_t s = 0; s < totals.size(); ++s) {
            if (std::isfinite(statistics[s])) {
                totals[s] += statistics[s];
                ++directions[s];
            }
        }
    }
    for (size_t s = 0; s < totals.size(); ++s) {
        totals[s] = directions[s] > 0 ? totals[s] / directions[s] : kNaN;
    }
    return totals;
}

// The fraction of the window's centres in each pattern bin; NaN without a
// centre.
std::vector<double> referencePatterns(const Reference& r, const ReferenceWindow& window) {
    // Counter-clockwise from the right, y pointing down.
    const std::array<std::pair<int64_t, int64_t>, 8> ring = {
        {{1, 0}, {1, -1}, {0, -1}, {-1, -1}, {-1, 0}, {-1, 1}, {0, 1}, {1, 1}}};
    std::vector<double> bins(tk::kPatternBins, 0.0);
    double centres = 0.0;
    for (int64_t y = window.top; y < window.bottom; ++y) {
        for (int64_t x = window.left; x < window.right; ++x) {
            const double centre = r.sample(x, y);
            bool isCentre = !std::isnan(centre);
            uint32_t pattern = 0;
            for (size_t bit = 0; isCentre && bit < ring.size(); ++bit) {
                const int64_t nx = x + ring[bit].first;
                const int64_t ny = y + ring[bit].second;
                isCentre = window.contains(nx, ny) && !std::isnan(r.sample(nx, ny));
                if (isCentre && r.sample(nx, ny) >= centre) {
                    pattern |= 1u << bit;
                }
            }
            if (isCentre) {
                bins[tk::kBinOfPattern[pattern]] += 1.0;
                centres += 1.0;
            }
        }
    }
    for (double& bin : bins) {
        bin = centres > 0.0 ? bin / centres : kNaN;
    }
    return bins;
}

double referenceEntropy(const Reference& r, const std::vector<double>& samples) {
    if (samples.empty()) {
        return kNaN;
    }
    std::map<size_t, int> histogram;
    for (const double v : samples) {
        ++histogram[referenceLevel(r, v)];
    }
    std::vector<int> counts;
    for (const auto& level : histogram) {
        counts.push_back(level.second);
    }
    return entropyOf(counts);
}

// The population standard deviation in two passes; NaN without a sample, and
// with an infinite one, whose deviation from the mean is NaN.
double referenceStdDev(const std::vector<double>& samples) {
    const auto count = static_cast<double>(samples.size());
    double sum = 0.0;
    for (const double v : samples) {
        sum += v;
    }
    const double mean = sum / count;
    double squares = 0.0;
    for (const double v : samples) {
        squares += (v - mean) * (v - mean);
    }
    return std::sqrt(squares / count);
}

// The planes of kAllFeatures at the pixel (x, y), in the canonical order.
std::vector<double> referenceFigures(const Reference& r, int64_t x, int64_t y) {
    const ReferenceWindow window = referenceWindow(r, x, y);
    std::vector<double> figures;
    for (const int64_t distance : r.distances) {
        const std::vector<double> haralick = referenceHaralick(r, window, distance);
        figures.insert(figures.end(), haralick.begin(), haralick.end());
    }
    const std::vector<double> patterns = referencePatterns(r, window);
    figures.insert(figures.end(), patterns.begin(), patterns.end());
    const std::vector<double> samples = referenceSamples(r, window);
    figures.push_back(referenceEntropy(r, samples));
    figures.push_back(referenceStdDev(samples));
    return figures;
}

// Compares every pixel of every plane; the last plane is localStdDev.
void expectMatchesReference(const ts::Image& image, const Reference& r) {
    ASSERT_EQ(image.width, r.width);
    ASSERT_EQ(image.height, r.height);
    for (int64_t y = 0; y < r.height; ++y) {
        for (int64_t x = 0; x < r.width; ++x) {
            const std::vector<double> want = referenceFigures(r, x, y);
            ASSERT_EQ(image.planes.size(), want.size());
            for (size_t p = 0; p < want.size(); ++p) {
                const double got = image.at(static_cast<int32_t>(p), x, y);
                if (std::isnan(want[p])) {
                    ASSERT_TRUE(std::isnan(got)) << "plane " << p << " at " << x << ", " << y << " is " << got;
                    continue;
                }
                double tolerance =
                    p + 1 == want.size() ? 1e-7 * 17.0 : std::max(1e-12, 1e-9 * std::abs(want[p]));
                if (image.types[p] == DataType::Float32) {
                    // The rounding of the figure to the plane's type: half a unit
                    // in the last place.
                    tolerance += std::abs(want[p]) * std::numeric_limits<float>::epsilon() / 2.0;
                }
                ASSERT_NEAR(got, want[p], tolerance) << "plane " << p << " at " << x << ", " << y;
            }
        }
    }
}

// Values between -5 and 12.
double wholePattern(int64_t x, int64_t y) {
    return std::sin(static_cast<double>(x) * 0.37) * 3.0 + std::cos(static_cast<double>(y) * 0.21) * 2.0 +
           static_cast<double>((x * y) % 7);
}

// The pattern with a patch of 6 x 5 NaN.
double referencePattern(int64_t x, int64_t y) {
    return x >= 20 && x < 26 && y >= 8 && y < 13 ? kNaN : wholePattern(x, y);
}

// The pattern scaled into the samples of UInt8, without the patch.
double referenceBytePattern(int64_t x, int64_t y) {
    return std::floor((wholePattern(x, y) + 5.0) / 17.0 * 255.0);
}

// ---------------------------------------------------------------------------

} // namespace

TEST(PixelTexture, TheCatalogDescribesTheOperation) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    // Name and declared default, null for none.
    const std::vector<std::pair<std::string, std::string>> want = {
        {"features", std::string("\"") + kDefaultFeatures + "\""},
        {"levels", "8"},
        {"rangeMin", "null"},
        {"rangeMax", "null"},
        {"distancesPx", "\"1\""},
        {"windowPx", "15"}};
    std::vector<std::pair<std::string, std::string>> got;
    for (int32_t i = 0; i < catalog.parameterCount(kName); ++i) {
        const ParameterDescriptor& parameter = catalog.parameterAt(kName, i);
        got.emplace_back(parameter.name(), parameter.hasDefault() ? parameter.defaultJson() : "null");
        EXPECT_FALSE(parameter.isRequired()) << parameter.name();
    }
    EXPECT_EQ(got, want);
    EXPECT_GT(catalog.describe(kName, nullptr, 0), 0);
    EXPECT_EQ(catalog.arity(kName), ChannelArity::Joint);
    EXPECT_FALSE(catalog.producesObjects(kName));

    const Halo halo = catalog.halo(kName);
    EXPECT_EQ(halo.left, kRadius);
    EXPECT_EQ(halo.top, kRadius);
    EXPECT_EQ(halo.right, kRadius);
    EXPECT_EQ(halo.bottom, kRadius);

    const OperationPtr created = makePixelTexture(PixelTextureParameters());
    EXPECT_EQ(created->outputPlaneCount(1), 6);
    EXPECT_EQ(refusal([&] { created->outputPlaneCount(3); }), "pixel.texture: takes one input plane, got 3");
    EXPECT_EQ(created->outputType(DataType::Byte), DataType::Float32);
    EXPECT_EQ(created->outputType(DataType::Float64), DataType::Float64);
}

TEST(PixelTexture, TheCatalogCreatesItWithARange) {
    const OperationPtr op = makePixelTexture(PixelTextureParameters().range(0.0, 1.0).distancesPx("1,2"));
    const OperationPtr created = OperationCatalog::instance().create(kName, op->parameters());
    EXPECT_EQ(created->outputPlaneCount(1), 10);
}

TEST(PixelTexture, RefusalsAtCreation) {
    using P = PixelTextureParameters;
    const auto refused = [](const P& parameters) { return refusal([&] { makePixelTexture(parameters); }); };
    const auto message = [](const char* key, const std::string& problem) {
        return std::string("pixel.texture: parameter '") + key + "' " + problem;
    };
    ASSERT_EQ(refused(P()), "");
    EXPECT_EQ(refused(P().features("")), message("features", "must not be empty"));
    for (const char* word : {"texture", "lbp.10", "lbp.01", "lbp.", "haralick.", "haralick.Contrast", "Entropy"}) {
        EXPECT_EQ(refused(P().features(word)),
                  message("features", std::string("names an unknown feature '") + word + "'"));
    }
    EXPECT_EQ(refused(P().features("entropy,")), message("features", "names an unknown feature ''"));
    const std::vector<std::pair<const char*, const char*>> repeats = {
        {"entropy,entropy", "entropy"},
        {"localStdDev, localStdDev", "localStdDev"},
        {"haralick,haralick.contrast", "haralick.contrast"},
        {"haralick.contrast,haralick", "haralick"},
        {"lbp,lbp.3", "lbp.3"},
        {"lbp.3,lbp", "lbp"}};
    for (const auto& repeat : repeats) {
        EXPECT_EQ(refused(P().features(repeat.first)),
                  message("features", std::string("selects a plane twice with '") + repeat.second + "'"));
    }
    for (const int32_t levels : {1, 65}) {
        EXPECT_EQ(refused(P().levels(levels)), message("levels", "must be between 2 and 64")) << levels;
    }
    for (const int32_t side : {1, 4, 65}) {
        EXPECT_EQ(refused(P().windowPx(side)), message("windowPx", "must be odd and between 3 and 63")) << side;
    }
    for (const char* list : {"", "a", "0", "65", "2,1", "1,1", "1,2,3,4,5,6,7,8,9"}) {
        EXPECT_EQ(refused(P().distancesPx(list)),
                  message("distancesPx", "must list one to eight increasing integers between 1 and 64"))
            << list;
    }
    EXPECT_EQ(refused(P().distancesPx("15").windowPx(15)), message("distancesPx", "must list distances below windowPx"));
    EXPECT_EQ(refused(P().distancesPx("1,14").windowPx(15)), "");
    EXPECT_EQ(refused(P().range(kNaN, 1.0)), message("rangeMin", "must be finite"));
    EXPECT_EQ(refused(P().range(0.0, kInfinity)), message("rangeMax", "must be finite"));
    for (const double maximum : {1.0, 0.0}) {
        EXPECT_EQ(refused(P().range(1.0, maximum)), message("rangeMax", "must be above rangeMin")) << maximum;
    }
    for (const char* key : {"rangeMin", "rangeMax"}) {
        const std::string text = refusal(
            [key] { OperationCatalog::instance().create(kName, OperationParameters().setDouble(key, 1.0)); });
        EXPECT_NE(text.find(message(key, "is set alone; rangeMin and rangeMax are set together")), std::string::npos)
            << text;
    }
    // The ends of each bound.
    EXPECT_EQ(refused(P().levels(2).windowPx(3)), "");
    EXPECT_EQ(refused(P().levels(64).windowPx(63).distancesPx("62")), "");
}

TEST(PixelTexture, PlanesComeInCanonicalOrder) {
    const auto flat = sceneOf([](int64_t, int64_t) { return 100.0; }, slideio::DataType::DT_Byte);
    const ts::Image image =
        run(flat, PixelTextureParameters().features("localStdDev,lbp.8, haralick.contrast ,entropy").distancesPx("1,3"));
    // Contrast at distances 1 and 3, lbp.8, entropy, localStdDev.
    ASSERT_EQ(image.planes.size(), 5u);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_EQ(image.at(2, x, y), 1.0) << x << ", " << y;
            for (const int32_t plane : {0, 1, 3, 4}) {
                ASSERT_EQ(image.at(plane, x, y), 0.0) << plane << " at " << x << ", " << y;
            }
        }
    }
    // On a checkerboard the last two planes differ, which pins their order.
    const ts::Image reversed = run(sceneOf(checkerboard, slideio::DataType::DT_Float64),
                                   PixelTextureParameters().features("localStdDev,entropy").range(0.0, 1.0));
    ASSERT_EQ(reversed.planes.size(), 2u);
    EXPECT_NEAR(reversed.at(0, 20, 20), entropyOf({113, 112}), 1e-12);
    EXPECT_NEAR(reversed.at(1, 20, 20), std::sqrt(113.0 * 112.0) / 225.0, 1e-12);

    const OperationPtr full = makePixelTexture(
        PixelTextureParameters().features("haralick,lbp,entropy,localStdDev").distancesPx("1,3"));
    EXPECT_EQ(full->outputPlaneCount(1), 38);
}

// Float16 input is refused alike, but the synthetic scene cannot serve it.
TEST(PixelTexture, FloatInputNeedsARange) {
    for (const auto& type : {std::make_pair(slideio::DataType::DT_Float32, "Float32"),
                             std::make_pair(slideio::DataType::DT_Float64, "Float64")}) {
        const auto scene = sceneOf([](int64_t, int64_t) { return 0.5; }, type.first);
        std::string message;
        try {
            run(scene, PixelTextureParameters().features("entropy"));
        } catch (const ProcessorError& e) {
            message = e.what();
        }
        EXPECT_NE(message.find(kName), std::string::npos) << message;
        EXPECT_NE(message.find(type.second), std::string::npos) << message;
        EXPECT_NE(message.find("rangeMin"), std::string::npos) << message;
        EXPECT_NE(message.find("rangeMax"), std::string::npos) << message;
        EXPECT_EQ(run(scene, PixelTextureParameters().features("entropy").range(0.0, 1.0)).at(0, 20, 20), 0.0);
    }
}

TEST(PixelTexture, UInt16QuantisesOverTheTypeRangeByDefault) {
    const auto ramp = [](int64_t x, int64_t) { return std::floor(4095.0 * static_cast<double>(x) / (kWidth - 1)); };
    const auto scene = sceneOf(ramp, slideio::DataType::DT_UInt16);
    const ts::Image byType = run(scene, PixelTextureParameters().features("entropy").windowPx(15));
    const ts::Image byRange = run(scene, PixelTextureParameters().features("entropy").windowPx(15).range(0.0, 4095.0));
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_EQ(byType.at(0, x, y), 0.0) << x << ", " << y;
            if (isWhole(x, y)) {
                ASSERT_GT(byRange.at(0, x, y), 0.0) << x << ", " << y;
            }
        }
    }
}

// Float64 input where a figure is compared more closely than a Float32 plane holds it.
TEST(PixelTexture, ARampHasAKnownLocalStdDev) {
    const auto scene =
        sceneOf([](int64_t x, int64_t) { return static_cast<double>(x); }, slideio::DataType::DT_Float64);
    const ts::Image image =
        run(scene, PixelTextureParameters().features("localStdDev").windowPx(15).range(0.0, 1000.0));
    const double whole = std::sqrt(224.0 / 12.0);
    const double edge = std::sqrt(63.0 / 12.0); // of 8 columns
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = kRadius; x < kWidth - kRadius; ++x) {
            ASSERT_NEAR(image.at(0, x, y), whole, 1e-9 * whole) << x << ", " << y;
        }
        ASSERT_NEAR(image.at(0, 0, y), edge, 1e-9 * edge) << y;
        ASSERT_NEAR(image.at(0, kWidth - 1, y), edge, 1e-9 * edge) << y;
    }
}

TEST(PixelTexture, AFlatWindowInATexturedTileIsExactlyZero) {
    constexpr int64_t kLeft = 12;
    constexpr int64_t kTop = 9;
    constexpr int64_t kSide = 21;
    const auto inPatch = [](int64_t x, int64_t y, int64_t margin) {
        return x >= kLeft + margin && x < kLeft + kSide - margin && y >= kTop + margin && y < kTop + kSide - margin;
    };
    const auto pattern = [inPatch](int64_t x, int64_t y) {
        return inPatch(x, y, 0) ? 37.0 : static_cast<double>((x * x + 7 * y * x + 3 * y) % 251);
    };
    const PixelTextureParameters parameters =
        PixelTextureParameters().features("localStdDev").windowPx(5).range(0.0, 255.0);
    for (const auto& type : {std::make_pair(slideio::DataType::DT_Byte, "UInt8"),
                             std::make_pair(slideio::DataType::DT_Float32, "Float32")}) {
        const auto scene = sceneOf(pattern, type.first);
        for (const int32_t tileSize : {16, 37, 256}) {
            const ts::Image image = run(scene, parameters, tileSize);
            for (int64_t y = 0; y < kHeight; ++y) {
                for (int64_t x = 0; x < kWidth; ++x) {
                    if (inPatch(x, y, 2)) {
                        ASSERT_EQ(image.at(0, x, y), 0.0)
                            << type.second << ", tile " << tileSize << ": " << x << ", " << y;
                    }
                }
            }
        }
    }
}

TEST(PixelTexture, AnOutlierElsewhereInTheTileDoesNotChangeLocalStdDev) {
    const auto texture = [](int64_t x, int64_t y) { return static_cast<double>((x * 7 + y * 3) % 5); };
    // A usual no-data value, far outside the window of the pixel checked. Tiles
    // of 16 pixels keep the two apart; one of 256 holds both.
    const auto scene =
        sceneOf([texture](int64_t x, int64_t y) { return x == 40 && y == 35 ? -3.4e38 : texture(x, y); });
    std::vector<double> samples;
    for (int64_t y = 8; y <= 12; ++y) {
        for (int64_t x = 8; x <= 12; ++x) {
            samples.push_back(texture(x, y));
        }
    }
    const double want = referenceStdDev(samples);
    ASSERT_GT(want, 1.0);
    for (const int32_t tileSize : {16, 256}) {
        const ts::Image image =
            run(scene, PixelTextureParameters().features("localStdDev").windowPx(5).range(0.0, 4.0), tileSize);
        EXPECT_NEAR(image.at(0, 10, 10), want, 1e-6 * want) << "tile " << tileSize;
    }
}

TEST(PixelTexture, ACheckerboardHasAKnownEntropy) {
    const auto scene = sceneOf(checkerboard, slideio::DataType::DT_Float64);
    const ts::Image image =
        run(scene, PixelTextureParameters().features("entropy,localStdDev").windowPx(15).range(0.0, 1.0));
    const double entropy = entropyOf({113, 112});
    for (int64_t y = kRadius; y < kHeight - kRadius; ++y) {
        for (int64_t x = kRadius; x < kWidth - kRadius; ++x) {
            const double ones = ((x + y) % 2 == 1 ? 113.0 : 112.0) / 225.0;
            ASSERT_NEAR(image.at(0, x, y), entropy, 1e-12) << x << ", " << y;
            ASSERT_NEAR(image.at(1, x, y), std::sqrt(ones * (1.0 - ones)), 1e-12) << x << ", " << y;
        }
    }
}

TEST(PixelTexture, ARangeClipsSamplesOutsideIt) {
    const auto scene =
        sceneOf([](int64_t x, int64_t) { return static_cast<double>(x); }, slideio::DataType::DT_Float64);
    const ts::Image image =
        run(scene, PixelTextureParameters().features("entropy,localStdDev").windowPx(15).range(2.0, 6.0));
    // Columns 0 to 14: 0 to 2 in level 0, then 3, 4 and 5 in levels 2, 4 and 6,
    // and 6 to 14 in level 7.
    EXPECT_NEAR(image.at(0, 7, 20), entropyOf({3, 1, 1, 1, 9}), 1e-12);
    // Columns 23 to 37 all lie above the range.
    EXPECT_EQ(image.at(0, 30, 20), 0.0);
    // The deviation is of the samples, not of the clipped ones.
    EXPECT_NEAR(image.at(1, 30, 20), std::sqrt(224.0 / 12.0), 1e-9);
}

TEST(PixelTexture, NaNIsNotASample) {
    const auto hole = sceneOf([](int64_t x, int64_t y) { return x == 20 && y == 18 ? kNaN : 5.0; });
    const ts::Image image = run(hole, PixelTextureParameters().features("entropy,localStdDev").range(0.0, 10.0));
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_EQ(image.at(0, x, y), 0.0) << x << ", " << y;
            ASSERT_EQ(image.at(1, x, y), 0.0) << x << ", " << y;
        }
    }
}

TEST(PixelTexture, AnAllNaNWindowIsNaNEverywhere) {
    const auto nothing = sceneOf([](int64_t, int64_t) { return kNaN; }, slideio::DataType::DT_Float32, 3, 3);
    const ts::Image image =
        run(nothing, PixelTextureParameters().features(kAllFeatures).windowPx(3).range(0.0, 10.0));
    ASSERT_EQ(image.planes.size(), 25u);
    for (int64_t y = 0; y < 3; ++y) {
        for (int64_t x = 0; x < 3; ++x) {
            for (int32_t plane = 0; plane < 25; ++plane) {
                EXPECT_TRUE(std::isnan(image.at(plane, x, y))) << plane << " at " << x << ", " << y;
            }
        }
    }
}

TEST(PixelTexture, InfinityIsASample) {
    const auto scene = sceneOf([](int64_t x, int64_t y) { return x == 20 && y == 18 ? kInfinity : 1.0; });
    const ts::Image image = run(scene, PixelTextureParameters()
                                           .features("haralick.contrast,lbp.0,lbp.8,entropy,localStdDev")
                                           .windowPx(5)
                                           .range(0.0, 2.0));
    ASSERT_EQ(image.planes.size(), 5u);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const int64_t away = std::max(std::abs(x - 20), std::abs(y - 18));
            // The infinity is above its neighbours, and each of them is a centre
            // with no neighbour below it. Two pixels away it is no centre.
            ASSERT_NEAR(image.at(1, x, y), away <= 1 ? 1.0 / 9.0 : 0.0, 1e-7) << x << ", " << y;
            ASSERT_NEAR(image.at(2, x, y), away <= 1 ? 8.0 / 9.0 : 1.0, 1e-7) << x << ", " << y;
            if (away <= 2) {
                ASSERT_NEAR(image.at(3, x, y), entropyOf({24, 1}), 1e-7) << x << ", " << y;
                ASSERT_TRUE(std::isnan(image.at(4, x, y))) << x << ", " << y;
            } else {
                // Also where the window has slid past the infinity.
                ASSERT_EQ(image.at(0, x, y), 0.0) << x << ", " << y;
                ASSERT_EQ(image.at(3, x, y), 0.0) << x << ", " << y;
                ASSERT_EQ(image.at(4, x, y), 0.0) << x << ", " << y;
            }
        }
    }
    // The infinity is in level 7 and the rest in level 4: in each direction two
    // pairs differ by 3, of 20 along the axes and of 16 along the diagonals.
    EXPECT_NEAR(image.at(0, 20, 18), (2.0 * 9.0 * 2.0 / 20.0 + 2.0 * 9.0 * 2.0 / 16.0) / 4.0, 1e-6);
}

TEST(PixelTexture, ACheckerboardAveragesTheFourDirections) {
    const auto scene = sceneOf(checkerboard, slideio::DataType::DT_Float64);
    const ts::Image image =
        run(scene, PixelTextureParameters().features("haralick").levels(8).windowPx(15).range(0.0, 1.0));
    // Every axial pair is of the levels 0 and 7, every diagonal pair of one
    // level, half of them of each: the figures of measure.texture's test of this
    // name.
    const std::vector<std::pair<const char*, double>> want = {
        {"angularSecondMoment", 0.5},
        {"contrast", 24.5},
        {"correlation", 0.0},
        {"variance", 12.25},
        {"inverseDifferenceMoment", 0.51},
        {"sumAverage", 7.0},
        {"sumVariance", 24.5},
        {"sumEntropy", 0.5},
        {"entropy", 1.0},
        {"differenceVariance", 0.0},
        {"differenceEntropy", 0.0},
        {"informationMeasure1", -1.0},
        {"informationMeasure2", std::sqrt(1.0 - std::exp(-2.0))}};
    ASSERT_EQ(image.planes.size(), want.size());
    for (int64_t y = kRadius; y < kHeight - kRadius; ++y) {
        for (int64_t x = kRadius; x < kWidth - kRadius; ++x) {
            for (size_t s = 0; s < want.size(); ++s) {
                ASSERT_NEAR(image.at(static_cast<int32_t>(s), x, y), want[s].second, 1e-12)
                    << want[s].first << " at " << x << ", " << y;
            }
        }
    }
}

TEST(PixelTexture, AFlatWindowLeavesTheUndefinedStatisticsNaN) {
    const auto flat = sceneOf([](int64_t, int64_t) { return 100.0; }, slideio::DataType::DT_Byte);
    const ts::Image image = run(flat, PixelTextureParameters().features("haralick"));
    ASSERT_EQ(image.planes.size(), 13u);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_EQ(image.at(0, x, y), 1.0) << "angularSecondMoment at " << x << ", " << y;
            ASSERT_EQ(image.at(1, x, y), 0.0) << "contrast at " << x << ", " << y;
            ASSERT_TRUE(std::isnan(image.at(2, x, y))) << "correlation at " << x << ", " << y;
            ASSERT_EQ(image.at(4, x, y), 1.0) << "inverseDifferenceMoment at " << x << ", " << y;
            ASSERT_EQ(image.at(8, x, y), 0.0) << "entropy at " << x << ", " << y;
            ASSERT_TRUE(std::isnan(image.at(11, x, y))) << "informationMeasure1 at " << x << ", " << y;
            ASSERT_EQ(image.at(12, x, y), 0.0) << "informationMeasure2 at " << x << ", " << y;
        }
    }
}

TEST(PixelTexture, TwoDistancesGiveTwoPlaneSets) {
    const auto scene = sceneOf(checkerboard, slideio::DataType::DT_Float64);
    const ts::Image image =
        run(scene, PixelTextureParameters().features("haralick.contrast").distancesPx("1,2").range(0.0, 1.0));
    ASSERT_EQ(image.planes.size(), 2u);
    for (int64_t y = kRadius; y < kHeight - kRadius; ++y) {
        for (int64_t x = kRadius; x < kWidth - kRadius; ++x) {
            ASSERT_NEAR(image.at(0, x, y), 24.5, 1e-12) << x << ", " << y;
            // Two pixels apart, every pair is of one level.
            ASSERT_EQ(image.at(1, x, y), 0.0) << x << ", " << y;
        }
    }
}

TEST(PixelTexture, TheLargestDistanceStillPairs) {
    const auto scene = sceneOf([](int64_t x, int64_t) { return static_cast<double>(x % 8); });
    const ts::Image image = run(
        scene,
        PixelTextureParameters().features("haralick.contrast").levels(8).distancesPx("4").windowPx(5).range(0.0, 8.0));
    for (int64_t y = 2; y < kHeight - 2; ++y) {
        for (int64_t x = 2; x < kWidth - 2; ++x) {
            // The levels four columns apart differ by 4, also across the wrap; the
            // vertical pairs are of one level.
            ASSERT_NEAR(image.at(0, x, y), (16.0 + 16.0 + 0.0 + 16.0) / 4.0, 1e-12) << x << ", " << y;
        }
    }
}

TEST(PixelTexture, APairWithANaNEndIsNotCounted) {
    const PixelTextureParameters parameters =
        PixelTextureParameters()
            .features("haralick.contrast,haralick.angularSecondMoment,haralick.inverseDifferenceMoment,entropy")
            .windowPx(3)
            .range(0.0, 10.0);
    const auto column = sceneOf([](int64_t x, int64_t) { return x == 20 ? kNaN : 5.0; });
    const ts::Image image = run(column, parameters);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            // The probabilities sum to 1, all in one cell.
            ASSERT_EQ(image.at(0, x, y), 1.0) << x << ", " << y;
            ASSERT_EQ(image.at(1, x, y), 0.0) << x << ", " << y;
            ASSERT_EQ(image.at(2, x, y), 1.0) << x << ", " << y;
        }
    }
    // Samples three pixels apart: a window holds one of them and no pair.
    const auto isolated = sceneOf([](int64_t x, int64_t y) { return x % 3 == 0 && y % 3 == 0 ? 5.0 : kNaN; });
    const ts::Image alone = run(isolated, parameters);
    for (int64_t y = 1; y < kHeight - 1; ++y) {
        for (int64_t x = 1; x < kWidth - 1; ++x) {
            for (const int32_t plane : {0, 1, 2}) {
                ASSERT_TRUE(std::isnan(alone.at(plane, x, y))) << plane << " at " << x << ", " << y;
            }
            ASSERT_EQ(alone.at(3, x, y), 0.0) << x << ", " << y;
        }
    }
}

TEST(PixelTexture, AFlatWindowIsAllBinEight) {
    const auto flat = sceneOf([](int64_t, int64_t) { return 100.0; }, slideio::DataType::DT_Byte);
    const ts::Image image = run(flat, PixelTextureParameters().features("lbp"));
    ASSERT_EQ(image.planes.size(), 10u);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            for (int32_t bin = 0; bin < 10; ++bin) {
                ASSERT_EQ(image.at(bin, x, y), bin == 8 ? 1.0 : 0.0) << bin << " at " << x << ", " << y;
            }
        }
    }
    // A window of 3 pixels has one centre, and none where the level clips it.
    const ts::Image smallest = run(flat, PixelTextureParameters().features("lbp").windowPx(3));
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const bool whole = x > 0 && y > 0 && x < kWidth - 1 && y < kHeight - 1;
            for (int32_t bin = 0; bin < 10; ++bin) {
                if (whole) {
                    ASSERT_EQ(smallest.at(bin, x, y), bin == 8 ? 1.0 : 0.0) << bin << " at " << x << ", " << y;
                } else {
                    ASSERT_TRUE(std::isnan(smallest.at(bin, x, y))) << bin << " at " << x << ", " << y;
                }
            }
        }
    }
}

TEST(PixelTexture, ABrightPixelMakesOneBinZeroCentre) {
    const auto scene = sceneOf([](int64_t x, int64_t y) { return x == 20 && y == 20 ? 1.0 : 0.0; },
                               slideio::DataType::DT_Float64);
    const ts::Image image = run(scene, PixelTextureParameters().features("lbp").windowPx(5).range(0.0, 1.0));
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            // The bright pixel is a centre of the windows at most one pixel away.
            // Two pixels away it is in the window, as a neighbour only.
            const bool centre = std::abs(x - 20) <= 1 && std::abs(y - 20) <= 1;
            for (int32_t bin = 0; bin < 10; ++bin) {
                double want = 0.0;
                if (bin == 0) {
                    want = centre ? 1.0 / 9.0 : 0.0;
                } else if (bin == 8) {
                    want = centre ? 8.0 / 9.0 : 1.0;
                }
                ASSERT_NEAR(image.at(bin, x, y), want, 1e-12) << bin << " at " << x << ", " << y;
            }
        }
    }
}

TEST(PixelTexture, ACentreBesideANaNHasNoPattern) {
    // The bright pixel's pattern would be in bin 0, were its neighbour a sample.
    const auto scene = sceneOf(
        [](int64_t x, int64_t y) {
            if (x == 21 && y == 20) {
                return kNaN;
            }
            return x == 20 && y == 20 ? 1.0 : 0.0;
        },
        slideio::DataType::DT_Float64);
    const PixelTextureParameters parameters = PixelTextureParameters().features("lbp.0,lbp.8").range(0.0, 1.0);
    const ts::Image image = run(scene, PixelTextureParameters(parameters).windowPx(5));
    EXPECT_EQ(image.at(0, 20, 20), 0.0);
    EXPECT_EQ(image.at(1, 20, 20), 1.0);
    // All nine centres of this window touch the NaN or are it.
    EXPECT_TRUE(std::isnan(image.at(0, 21, 20)));
    EXPECT_TRUE(std::isnan(image.at(1, 21, 20)));
}

TEST(PixelTexture, AgreesWithMeasureTextureOnASquareObject) {
    constexpr int64_t kLeft = 10;
    constexpr int64_t kTop = 12;
    constexpr int64_t kSide = 9;
    const auto pattern = [](int64_t x, int64_t y) { return static_cast<double>((x * 7 + y * 3) % 5); };
    // The last two leave figures out: the statistics a flat object does not
    // define, and the deviation of an infinite sample.
    const std::vector<std::pair<const char*, Sample>> samples = {
        {"pattern", pattern},
        {"flat", [](int64_t, int64_t) { return 2.0; }},
        {"infinity", [pattern](int64_t x, int64_t y) { return x == 13 && y == 15 ? kInfinity : pattern(x, y); }}};

    std::vector<std::string> names;
    for (const char* distance : {"1", "2"}) {
        for (const char* statistic :
             {"angularSecondMoment", "contrast", "correlation", "variance", "inverseDifferenceMoment", "sumAverage",
              "sumVariance", "sumEntropy", "entropy", "differenceVariance", "differenceEntropy", "informationMeasure1",
              "informationMeasure2"}) {
            names.push_back(std::string("texture.0.haralick.") + distance + "." + statistic);
        }
    }
    for (int bin = 0; bin < 10; ++bin) {
        names.push_back("texture.0.lbp." + std::to_string(bin));
    }
    names.emplace_back("texture.0.entropy");
    names.emplace_back("texture.0.localStdDev");

    for (const auto& sample : samples) {
        SCOPED_TRACE(sample.first);
        const auto scene = sceneOf(sample.second, slideio::DataType::DT_Float64);
        const std::map<std::string, double> measured =
            measureSquare(scene,
                          MeasureTextureParameters()
                              .objects("cells")
                              .features("Haralick,LocalBinaryPatterns,Entropy,LocalStdDev")
                              .levels(8)
                              .range(0.0, 4.0)
                              .distancesPx("1,2")
                              .windowPx(static_cast<int32_t>(kSide))
                              .maximumObjectSizePx(24),
                          kLeft, kTop, kSide);
        const ts::Image image = run(scene, PixelTextureParameters()
                                               .features("haralick,lbp,entropy,localStdDev")
                                               .levels(8)
                                               .range(0.0, 4.0)
                                               .distancesPx("1,2")
                                               .windowPx(static_cast<int32_t>(kSide)));
        ASSERT_EQ(image.planes.size(), names.size());
        size_t found = 0;
        for (size_t p = 0; p < names.size(); ++p) {
            const double got = image.at(static_cast<int32_t>(p), kLeft + kSide / 2, kTop + kSide / 2);
            const auto figure = measured.find(names[p]);
            if (figure == measured.end()) {
                EXPECT_TRUE(std::isnan(got)) << names[p] << " is " << got;
                continue;
            }
            ++found;
            const double tolerance = names[p] == "texture.0.localStdDev"
                                         ? 1e-7 * 4.0
                                         : std::max(1e-12, 1e-9 * std::abs(figure->second));
            EXPECT_NEAR(got, figure->second, tolerance) << names[p];
        }
        // Every measurement has its plane, and some are left out but of the pattern.
        EXPECT_EQ(found, measured.size());
        EXPECT_EQ(found == names.size(), std::string(sample.first) == "pattern");
    }
}

TEST(PixelTexture, MatchesAPerPixelBruteForceReference) {
    struct Case {
        int32_t levels;
        int32_t windowPx;
        const char* distancesPx;
        std::vector<int64_t> distances;
    };
    const std::vector<Case> cases = {{8, 5, "1,2", {1, 2}}, {22, 9, "1,3,5", {1, 3, 5}}};
    // Float64 planes hold the figures as closely as they are compared.
    const auto floatScene = sceneOf(referencePattern, slideio::DataType::DT_Float64);
    const auto byteScene = sceneOf(referenceBytePattern, slideio::DataType::DT_Byte);
    for (const Case& c : cases) {
        const PixelTextureParameters parameters = PixelTextureParameters()
                                                      .features(kAllFeatures)
                                                      .levels(c.levels)
                                                      .windowPx(c.windowPx)
                                                      .distancesPx(c.distancesPx);
        {
            SCOPED_TRACE(std::string("Float64, distances ") + c.distancesPx);
            expectMatchesReference(
                run(floatScene, PixelTextureParameters(parameters).range(-5.0, 12.0)),
                Reference{referencePattern, kWidth, kHeight, c.levels, -5.0, 12.0, c.windowPx, c.distances});
        }
        {
            SCOPED_TRACE(std::string("UInt8, distances ") + c.distancesPx);
            expectMatchesReference(
                run(byteScene, parameters),
                Reference{referenceBytePattern, kWidth, kHeight, c.levels, 0.0, 255.0, c.windowPx, c.distances});
        }
    }
}

TEST(PixelTexture, ALevelSmallerThanTheWindowIsStillValued) {
    constexpr int64_t kSide = 5;
    const Sample ramp = [](int64_t x, int64_t y) { return static_cast<double>(x + kSide * y); };
    const auto sceneOfSide = [](const Sample& sample) {
        return sceneOf(sample, slideio::DataType::DT_Float64, kSide, kSide);
    };
    const PixelTextureParameters parameters = PixelTextureParameters().windowPx(15).range(0.0, 25.0);
    const ts::Image image = run(sceneOfSide(ramp), PixelTextureParameters(parameters).features(kAllFeatures));
    // A brighter pixel in the middle is the one of the nine centres in bin 0.
    const ts::Image peak =
        run(sceneOfSide([ramp](int64_t x, int64_t y) { return x == 2 && y == 2 ? 100.0 : ramp(x, y); }),
            PixelTextureParameters(parameters).features("lbp.0"));
    ASSERT_EQ(image.planes.size(), 25u);
    for (int64_t y = 0; y < kSide; ++y) {
        for (int64_t x = 0; x < kSide; ++x) {
            for (int32_t plane = 0; plane < 25; ++plane) {
                ASSERT_EQ(image.at(plane, x, y), image.at(plane, 0, 0)) << plane << " at " << x << ", " << y;
            }
            ASSERT_NEAR(peak.at(0, x, y), 1.0 / 9.0, 1e-12) << x << ", " << y;
        }
    }
    // The levels of 0 to 24, and the neighbours not below a centre: the right one
    // and the three under it.
    EXPECT_NEAR(image.at(23, 0, 0), entropyOf({4, 3, 3, 3, 3, 3, 3, 3}), 1e-12);
    EXPECT_NEAR(image.at(24, 0, 0), std::sqrt(624.0 / 12.0), 1e-9);
    EXPECT_EQ(image.at(13 + 4, 0, 0), 1.0);
}

TEST(PixelTexture, InvariantAtThreeTileSizes) {
    const PixelTextureParameters parameters =
        PixelTextureParameters().features(kAllFeatures).distancesPx("1,3").windowPx(9);
    const std::vector<std::pair<std::shared_ptr<slideio::Scene>, PixelTextureParameters>> runs = {
        {sceneOf(referencePattern, slideio::DataType::DT_Float64),
         PixelTextureParameters(parameters).range(-5.0, 12.0)},
        {sceneOf(referenceBytePattern, slideio::DataType::DT_Byte), parameters}};
    for (const auto& one : runs) {
        const ts::Image whole = run(one.first, one.second, 256);
        // The 26 haralick planes, the 10 lbp planes, entropy and localStdDev.
        ASSERT_EQ(whole.planes.size(), 38u);
        for (const int32_t tileSize : {16, 37}) {
            SCOPED_TRACE(std::string(dataTypeName(whole.types[0])) + " planes, tile " + std::to_string(tileSize));
            const ts::Image tiled = run(one.first, one.second, tileSize);
            ASSERT_EQ(tiled.planes.size(), whole.planes.size());
            for (size_t plane = 0; plane < whole.planes.size(); ++plane) {
                // Bit for bit, the NaN included.
                ASSERT_TRUE(tiled.planes[plane] == whole.planes[plane]) << "plane " << plane;
            }
        }
    }
}
