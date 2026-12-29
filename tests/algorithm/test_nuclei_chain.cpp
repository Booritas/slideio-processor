// Requirements: UR-SEG-8, UR-SEG-3, UR-SEG-15, UR-PIX-7, UR-PIX-8, UR-PIX-9, UR-PIX-13
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/algorithm/pixel/threshold.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <slideio/slideio/scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int64_t kWidth = 320;
constexpr int64_t kHeight = 280;
constexpr int64_t kRadius = 9;

struct Centre {
    int64_t x;
    int64_t y;
};

double measurement(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m) ? m.value() : std::numeric_limits<double>::quiet_NaN();
}

bool has(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m);
}

std::vector<Point64> ringOf(const Polygon& polygon, int32_t ring) {
    std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
    return points;
}

bool sameGeometry(const Polygon& a, const Polygon& b) {
    if (a.ringCount() != b.ringCount()) {
        return false;
    }
    for (int32_t r = 0; r < a.ringCount(); ++r) {
        if (a.ringIsHole(r) != b.ringIsHole(r)) {
            return false;
        }
        const std::vector<Point64> pa = ringOf(a, r);
        const std::vector<Point64> pb = ringOf(b, r);
        if (pa.size() != pb.size() || !std::equal(pa.begin(), pa.end(), pb.begin())) {
            return false;
        }
    }
    return true;
}

// Expects @p objects to equal @p reference object by object: ids, layers,
// rings point for point and every measurement exactly.
void expectSameObjects(const std::vector<ObjectRecord>& reference, const std::vector<ObjectRecord>& objects,
                       const std::string& label) {
    ASSERT_EQ(objects.size(), reference.size()) << label;
    for (size_t i = 0; i < reference.size(); ++i) {
        const ObjectRecord& want = reference[i];
        const ObjectRecord& got = objects[i];
        ASSERT_TRUE(got.id() == want.id()) << label << ", object " << i;
        EXPECT_EQ(got.layer(), want.layer()) << label << ", object " << i;
        EXPECT_TRUE(sameGeometry(got.geometry(), want.geometry())) << label << ", object " << i;
        ASSERT_EQ(got.measurements().count(), want.measurements().count()) << label << ", object " << i;
        for (int32_t k = 0; k < want.measurements().count(); ++k) {
            const Measurement m = want.measurements().at(k);
            ASSERT_TRUE(has(got, m.name())) << label << ", object " << i << ": " << m.name();
            EXPECT_EQ(measurement(got, m.name()), m.value()) << label << ", object " << i << ": " << m.name();
        }
    }
}

// Six pairs of touching discs, three columns by two rows, alternating
// horizontal and vertical pairs, centres 14 apart. Tile seams of 64, 100 and
// 257 pixels cut through several of them.
std::vector<Centre> discCentres() {
    std::vector<Centre> centres;
    for (int64_t row = 0; row < 2; ++row) {
        for (int64_t column = 0; column < 3; ++column) {
            const int64_t i = row * 3 + column;
            const int64_t cx = 60 + 105 * column - 15 * (column / 2) + (i * 3) % 7 - 3;
            const int64_t cy = 70 + 130 * row + (i * 5) % 7 - 3;
            if (i % 2 == 0) {
                centres.push_back({cx - 7, cy});
                centres.push_back({cx + 7, cy});
            } else {
                centres.push_back({cx, cy - 7});
                centres.push_back({cx, cy + 7});
            }
        }
    }
    return centres;
}

bool inDisc(const Centre& c, int64_t x, int64_t y) {
    const int64_t dx = x - c.x;
    const int64_t dy = y - c.y;
    return dx * dx + dy * dy <= kRadius * kRadius;
}

bool inPaleCentre(const Centre& c, int64_t x, int64_t y) {
    return std::abs(x - c.x) <= 1 && std::abs(y - c.y) <= 1;
}

bool inAnyDisc(const std::vector<Centre>& centres, int64_t x, int64_t y) {
    return std::any_of(centres.begin(), centres.end(), [x, y](const Centre& c) { return inDisc(c, x, y); });
}

// 0 in any disc's 3 x 3 pale centre (tested first, so all 12 discs have one,
// even where a neighbour covers it), else 200 inside a disc, else 0.
double ringNucleus(const std::vector<Centre>& centres, int64_t x, int64_t y) {
    if (std::any_of(centres.begin(), centres.end(), [x, y](const Centre& c) { return inPaleCentre(c, x, y); })) {
        return 0.0;
    }
    return inAnyDisc(centres, x, y) ? 200.0 : 0.0;
}

// Debris no nucleus touches, every piece's distance peak below 3: three 3 x 3
// specks, a line one pixel high, and a 4 x 4 spot two pixels right of the
// first pair of discs.
bool inDebris(int64_t x, int64_t y) {
    const auto square = [x, y](int64_t left, int64_t top, int64_t side) {
        return x >= left && x < left + side && y >= top && y < top + side;
    };
    return square(20, 20, 3) || square(300, 20, 3) || square(160, 140, 3) || (y == 250 && x >= 10 && x < 60) ||
           square(76, 65, 4);
}

// The chain of TouchingRingNucleiSeparatedAtThreeTileSizes; with @p open, the
// mask is opened first with an Ellipse of radius 6, the
// max(minimumMarkerValue, minimumMarkerDistancePx + 1) segment.hpp asks for.
PipelineSpec nucleiChain(bool open, WatershedUnreached unreached = WatershedUnreached::Fail) {
    PipelineSpec spec;
    spec.then(makeFixedThreshold(100.0, ThresholdDirection::Above)).then(makeFillHoles(8));
    if (open) {
        spec.then(makeOpen(StructuringElement(StructuringShape::Ellipse, 13, 13), 1));
    }
    spec.then(makeDistanceTransform(12))
        .then(makeWatershed(WatershedParameters()
                                .minimumMarkerDistancePx(5)
                                .maximumMarkerSpacingPx(16)
                                .minimumMarkerValue(3.0)
                                .unreachedForeground(unreached)));
    return spec;
}

} // namespace

TEST(NucleiChain, TouchingRingNucleiSeparatedAtThreeTileSizes) {
    const std::vector<Centre> centres = discCentres();
    ASSERT_EQ(centres.size(), 12u);
    const auto scene = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return ringNucleus(centres, x, y); });

    PipelineSpec spec;
    spec.then(makeFixedThreshold(100.0, ThresholdDirection::Above))
        .then(makeFillHoles(8))
        .then(makeDistanceTransform(12))
        .then(makeWatershed(WatershedParameters()
                                .minimumMarkerDistancePx(5)
                                .maximumMarkerSpacingPx(16)
                                .minimumMarkerValue(3.0)));

    const std::vector<ObjectRecord> reference = ts::runEagerObjects(scene, spec, 4096, 4);
    ASSERT_EQ(reference.size(), 12u);
    const double expectedArea = kPi * static_cast<double>(kRadius * kRadius);
    std::vector<bool> claimed(centres.size(), false);
    for (size_t i = 0; i < reference.size(); ++i) {
        const ObjectRecord& object = reference[i];
        EXPECT_NEAR(measurement(object, "area"), expectedArea, 0.1 * expectedArea) << "object " << i;
        // The centroid is in pixel-corner coordinates: pixel (x, y) spans [x, x + 1).
        const double cx = measurement(object, "centroid.x");
        const double cy = measurement(object, "centroid.y");
        int matches = 0;
        for (size_t d = 0; d < centres.size(); ++d) {
            if (std::abs(cx - (static_cast<double>(centres[d].x) + 0.5)) <= 1.5 &&
                std::abs(cy - (static_cast<double>(centres[d].y) + 0.5)) <= 1.5) {
                ++matches;
                EXPECT_FALSE(claimed[d]) << "disc " << d << " matched twice";
                claimed[d] = true;
            }
        }
        EXPECT_EQ(matches, 1) << "object " << i << " centroid " << cx << ", " << cy;
    }
    EXPECT_TRUE(std::all_of(claimed.begin(), claimed.end(), [](bool b) { return b; }));

    // fill_holes matters: every object is a single ring (no hole ring), and the
    // areas add up to exactly the pixels of the union of the 12 filled discs.
    int64_t unionPixels = 0;
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            unionPixels += inAnyDisc(centres, x, y) ? 1 : 0;
        }
    }
    double totalArea = 0.0;
    for (const ObjectRecord& object : reference) {
        EXPECT_EQ(object.geometry().ringCount(), 1);
        totalArea += measurement(object, "area");
    }
    EXPECT_EQ(totalArea, static_cast<double>(unionPixels));

    for (const int32_t tile : {64, 100, 257}) {
        const auto cut = std::count_if(reference.begin(), reference.end(), [tile](const ObjectRecord& r) {
            const Rect64 b = r.boundingBox();
            return b.x / tile != (b.x + b.width - 1) / tile || b.y / tile != (b.y + b.height - 1) / tile;
        });
        ASSERT_GE(cut, 1) << tile << "-pixel seams should cut an object";
        expectSameObjects(reference, ts::runEagerObjects(scene, spec, tile, 4), std::to_string(tile) + "-pixel tiles");
    }
}

// The marker spacing of the large-area chain: a touching pair of discs spans
// 33 x 19 pixels, so the spacing (and the size bound) must be at least 33.
constexpr int32_t kSpacing = 36;

// A solid band four spacings long and half a spacing high: tall enough to
// survive the opening by an Ellipse of radius 6.
bool inBand(int64_t x, int64_t y) {
    return x >= 90 && x < 90 + 4 * kSpacing && y >= 240 && y < 240 + kSpacing / 2;
}

// The chain of nucleiChain(true) with marker spacing kSpacing; with @p remove,
// pixel.remove_large_objects follows the opening.
PipelineSpec largeAreaChain(bool remove) {
    PipelineSpec spec;
    spec.then(makeFixedThreshold(100.0, ThresholdDirection::Above))
        .then(makeFillHoles(8))
        .then(makeOpen(StructuringElement(StructuringShape::Ellipse, 13, 13), 1));
    if (remove) {
        spec.then(makeRemoveLargeObjects(kSpacing));
    }
    spec.then(makeDistanceTransform(12))
        .then(makeWatershed(WatershedParameters()
                                .minimumMarkerDistancePx(5)
                                .maximumMarkerSpacingPx(kSpacing)
                                .minimumMarkerValue(3.0)));
    return spec;
}

TEST(NucleiChain, LargeStainedAreaRemovedBeforeWatershed) {
    const std::vector<Centre> centres = discCentres();
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_FALSE(inBand(x, y) && inAnyDisc(centres, x, y)) << x << ", " << y;
        }
    }
    const auto small = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return ringNucleus(centres, x, y); });
    const auto stained = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return inBand(x, y) ? 200.0 : ringNucleus(centres, x, y); });

    // (a) Today's refusal: the band is wider than maximumMarkerSpacingPx.
    try {
        ts::runEagerObjects(stained, largeAreaChain(false), 4096, 4);
        ADD_FAILURE() << "nothing thrown";
    } catch (const ProcessorError& e) {
        const std::string message = e.cause() != nullptr && e.cause()[0] != '\0' ? e.cause() : e.what();
        EXPECT_NE(message.find("maximumMarkerSpacingPx"), std::string::npos) << message;
    }

    // (b) With the step after the opening, the band is removed.
    const PipelineSpec spec = largeAreaChain(true);
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(small, spec, 4096, 4);
    ASSERT_EQ(reference.size(), 12u);
    const std::vector<ObjectRecord> objects = ts::runEagerObjects(stained, spec, 4096, 4);
    expectSameObjects(reference, objects, "one tile");
    for (const ObjectRecord& object : objects) {
        const Rect64 b = object.boundingBox();
        EXPECT_LE(b.width, kSpacing);
        EXPECT_LE(b.height, kSpacing);
    }

    // (c) The same at every tile size.
    for (const int32_t tile : {64, 100, 257}) {
        expectSameObjects(reference, ts::runEagerObjects(stained, spec, tile, 4),
                          std::to_string(tile) + "-pixel tiles");
    }
}

TEST(NucleiChain, OpeningClearsDebrisBelowTheMarkerFloor) {
    const std::vector<Centre> centres = discCentres();
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ASSERT_FALSE(inDebris(x, y) && inAnyDisc(centres, x, y)) << x << ", " << y;
        }
    }
    const auto clean = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return ringNucleus(centres, x, y); });
    const auto dirty = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return inDebris(x, y) ? 200.0 : ringNucleus(centres, x, y); });

    // Without the opening, the debris has no marker and fails the run; the
    // message names a debris pixel and the opening that would remove it.
    try {
        ts::runEagerObjects(dirty, nucleiChain(false), 4096, 4);
        ADD_FAILURE() << "nothing thrown";
    } catch (const ProcessorError& e) {
        const std::string message = e.cause() != nullptr && e.cause()[0] != '\0' ? e.cause() : e.what();
        const std::string prefix =
            "segment.watershed: no marker within maximumMarkerSpacingPx reaches the foreground at level pixel (";
        ASSERT_EQ(message.rfind(prefix, 0), 0u) << message;
        // "<x>, <y>)" follows the prefix.
        char* end = nullptr;
        const int64_t x = std::strtoll(message.c_str() + prefix.size(), &end, 10);
        ASSERT_EQ(std::string(end, 2), ", ") << message;
        const int64_t y = std::strtoll(end + 2, &end, 10);
        ASSERT_EQ(*end, ')') << message;
        EXPECT_TRUE(inDebris(x, y)) << message;
        EXPECT_NE(message.find("its peak is below minimumMarkerValue"), std::string::npos) << message;
        EXPECT_NE(message.find("open the mask first with an Ellipse element"), std::string::npos) << message;
    }

    // With it, the debris is gone and the nuclei are exactly those of the
    // clean mask, at every tile size.
    const PipelineSpec opened = nucleiChain(true);
    const std::vector<ObjectRecord> reference = ts::runEagerObjects(clean, opened, 4096, 4);
    ASSERT_EQ(reference.size(), 12u);
    expectSameObjects(reference, ts::runEagerObjects(dirty, opened, 4096, 4), "one tile");
    for (const int32_t tile : {64, 100, 257}) {
        expectSameObjects(reference, ts::runEagerObjects(dirty, opened, tile, 4),
                          std::to_string(tile) + "-pixel tiles");
    }
}

TEST(NucleiChain, DropEqualsFail) {
    const std::vector<Centre> centres = discCentres();
    const auto scene = ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte},
        [centres](int, int64_t x, int64_t y) { return ringNucleus(centres, x, y); });
    const PipelineSpec fail = nucleiChain(false);
    const PipelineSpec drop = nucleiChain(false, WatershedUnreached::Drop);
    for (const int32_t tile : {4096, 64, 100, 257}) {
        const ts::CountedRun failRun = ts::runEagerCounted(scene, fail, tile, 4);
        ASSERT_EQ(failRun.objects.size(), 12u) << tile;
        const ts::CountedRun dropRun = ts::runEagerCounted(scene, drop, tile, 4);
        expectSameObjects(failRun.objects, dropRun.objects, std::to_string(tile) + "-pixel tiles");
        EXPECT_EQ(dropRun.droppedPixels, 0) << tile << "-pixel tiles";
    }
}

namespace {

// The seeding fixture: a disc of radius 14 at (50, 60) holding two intensity
// centres 12 apart, Gaussian domes of width 3 on a plateau, and a plain disc of
// radius 10 at (120, 60). Both discs are convex, so each has one distance maximum.
constexpr int64_t kSeedWidth = 160;
constexpr int64_t kSeedHeight = 120;
constexpr Centre kDomedDisc{50, 60};
constexpr Centre kPlainDisc{120, 60};
constexpr Centre kLeftDome{44, 60};
constexpr Centre kRightDome{56, 60};

int64_t squaredDistance(const Centre& c, int64_t x, int64_t y) {
    return (x - c.x) * (x - c.x) + (y - c.y) * (y - c.y);
}

bool inDomedDisc(int64_t x, int64_t y) { return squaredDistance(kDomedDisc, x, y) <= 14 * 14; }

bool inPlainDisc(int64_t x, int64_t y) { return squaredDistance(kPlainDisc, x, y) <= 10 * 10; }

double dome(const Centre& c, int64_t x, int64_t y) {
    return 200.0 * std::exp(-static_cast<double>(squaredDistance(c, x, y)) / 18.0);
}

double seedingPixel(int64_t x, int64_t y) {
    const double plateau = inDomedDisc(x, y) || inPlainDisc(x, y) ? 60.0 : 0.0;
    return plateau + dome(kLeftDome, x, y) + dome(kRightDome, x, y);
}

int64_t pixelsIn(bool (*region)(int64_t, int64_t)) {
    int64_t count = 0;
    for (int64_t y = 0; y < kSeedHeight; ++y) {
        for (int64_t x = 0; x < kSeedWidth; ++x) {
            count += region(x, y) ? 1 : 0;
        }
    }
    return count;
}

std::shared_ptr<slideio::Scene> seedingScene() {
    return ts::makeSyntheticScene({{kSeedWidth, kSeedHeight, 0, 0}}, {slideio::DataType::DT_Float32},
                                  [](int, int64_t x, int64_t y) { return seedingPixel(x, y); });
}

// The seed stage: the blob response, then its maxima above 40.
PipelineSpec blobSeedChain() {
    PipelineSpec spec;
    spec.then(makeBlobResponse(2.0, 4.0, 3, BlobPolarity::Bright))
        .then(makeLocalMaxima(LocalMaximaParameters().minimumDistancePx(5).minimumValue(40.0).measurements(
            MeasurementSelection()
                .add(MeasurementKind::Area)
                .add(MeasurementKind::Centroid)
                .add(MeasurementKind::PlaneMean))));
    return spec;
}

// Today's single stage: the mask's distance transform, flooded from its own maxima.
PipelineSpec distanceSeededChain() {
    PipelineSpec spec;
    spec.then(makeFixedThreshold(50.0, ThresholdDirection::Above))
        .then(makeDistanceTransform(16))
        .then(makeWatershed(WatershedParameters().minimumMarkerDistancePx(5).maximumMarkerSpacingPx(32)));
    return spec;
}

// The mask stage: the stained areas as objects.
PipelineSpec maskChain() {
    PipelineSpec spec;
    spec.then(makeFixedThreshold(50.0, ThresholdDirection::Above))
        .then(makeConnectedComponents(ConnectedComponentsParameters()));
    return spec;
}

// The nuclei stage: the plane within the mask, 0 outside it, flooded from the seeds.
PipelineSpec blobSeededChain(WatershedUnreached unreached) {
    PipelineSpec spec;
    spec.operation("pixel.math", OperationParameters()
                                     .setString("operation", "Multiply")
                                     .setString("operand", "Auxiliary")
                                     .setString("auxiliaryName", "mask")
                                     .setInt("auxiliaryPlane", 0)
                                     .setString("outputType", "Float32"))
        .then(makeWatershed(WatershedParameters()
                                .markers(WatershedMarkers::AuxiliaryRaster)
                                .auxiliaryName("seeds")
                                .maximumMarkerSpacingPx(32)
                                .unreachedForeground(unreached)));
    return spec;
}

// The mask stage's objects as a Membership raster holds them: 1 inside any
// object, 0 elsewhere. Read from the label plane of the run that emitted them.
ts::AnchorSource membershipOf(const ts::EagerRun& mask) {
    return ts::AnchorSource(
        [labels = mask.raster](int64_t x, int64_t y) -> int64_t {
            return x >= 0 && y >= 0 && x < labels.width && y < labels.height && labels.at(0, x, y) != 0.0 ? 1 : 0;
        },
        DataType::Byte);
}

// The seeds as an ObjectAnchor raster holds them: a value of its own at each
// seed's pixel, -1 elsewhere.
ts::AnchorSource anchorsOf(const std::vector<ObjectRecord>& seeds) {
    std::vector<Point64> pixels;
    for (const ObjectRecord& seed : seeds) {
        pixels.push_back(seed.geometry().anchor());
    }
    return ts::AnchorSource([pixels](int64_t x, int64_t y) -> int64_t {
        for (size_t i = 0; i < pixels.size(); ++i) {
            if (pixels[i] == Point64{x, y}) {
                return static_cast<int64_t>(i);
            }
        }
        return -1;
    });
}

} // namespace

TEST(NucleiChain, BlobSeedsSeparateWhatDistanceSeedingMerges) {
    const auto scene = seedingScene();
    // The threshold gives the two discs exactly: the domes' tails stay below it outside.
    for (int64_t y = 0; y < kSeedHeight; ++y) {
        for (int64_t x = 0; x < kSeedWidth; ++x) {
            ASSERT_EQ(seedingPixel(x, y) > 50.0, inDomedDisc(x, y) || inPlainDisc(x, y)) << x << ", " << y;
        }
    }
    const auto domedPixels = static_cast<double>(pixelsIn(inDomedDisc));
    const auto plainPixels = static_cast<double>(pixelsIn(inPlainDisc));

    // Distance seeding: one object per disc, the two intensity centres merged.
    std::vector<ObjectRecord> merged = ts::runEagerObjects(scene, distanceSeededChain(), 128, 4);
    ASSERT_EQ(merged.size(), 2u);
    std::sort(merged.begin(), merged.end(), [](const ObjectRecord& a, const ObjectRecord& b) {
        return a.boundingBox().x < b.boundingBox().x;
    });
    EXPECT_EQ(measurement(merged[0], "area"), domedPixels);
    EXPECT_EQ(measurement(merged[1], "area"), plainPixels);

    // Blob seeding: one seed per intensity centre, none in the plain disc.
    std::vector<ObjectRecord> seeds = ts::runEagerObjects(scene, blobSeedChain(), 128, 4);
    ASSERT_EQ(seeds.size(), 2u);
    for (const int32_t tile : {60, 37}) {
        expectSameObjects(seeds, ts::runEagerObjects(scene, blobSeedChain(), tile, 4),
                          "seeds, " + std::to_string(tile) + "-pixel tiles");
    }
    std::sort(seeds.begin(), seeds.end(), [](const ObjectRecord& a, const ObjectRecord& b) {
        return a.geometry().anchor().x < b.geometry().anchor().x;
    });
    const Centre domes[] = {kLeftDome, kRightDome};
    for (size_t i = 0; i < seeds.size(); ++i) {
        const Point64 anchor = seeds[i].geometry().anchor();
        EXPECT_LE(std::abs(anchor.x - domes[i].x), 1) << "seed " << i << " at " << anchor.x << ", " << anchor.y;
        EXPECT_LE(std::abs(anchor.y - domes[i].y), 1) << "seed " << i << " at " << anchor.x << ", " << anchor.y;
        EXPECT_EQ(measurement(seeds[i], "area"), 1.0);
        EXPECT_GT(measurement(seeds[i], "plane.0.mean"), 40.0);
        // The middle of the scales 2, 2.83 and 4, the nearest to the domes' width of 3.
        EXPECT_NEAR(measurement(seeds[i], "plane.1.mean"), 2.0 * std::sqrt(2.0), 0.01);
    }

    // The plane within the mask, flooded from the seeds: the domed disc falls
    // into two objects, 321 and 292 pixels, that meet in the valley between the
    // domes. The valley's column, x = 50, goes to the left one.
    const ts::EagerRun mask = ts::runEagerAll(scene, maskChain(), 128, 4);
    ASSERT_EQ(mask.objects.size(), 2u);
    ts::AnchorSource membership = membershipOf(mask);
    ts::AnchorSource anchors = anchorsOf(seeds);
    const std::vector<std::pair<std::string, TileRasterSource*>> rasters{{"mask", &membership}, {"seeds", &anchors}};
    const PipelineSpec blobSeeded = blobSeededChain(WatershedUnreached::Drop);
    const std::vector<ObjectRecord> reference = ts::runWithRasters(scene, blobSeeded, 128, rasters);
    ASSERT_EQ(reference.size(), 2u);
    for (const int32_t tile : {60, 37}) {
        expectSameObjects(reference, ts::runWithRasters(scene, blobSeeded, tile, rasters),
                          std::to_string(tile) + "-pixel tiles");
    }
    std::vector<ObjectRecord> split = reference;
    std::sort(split.begin(), split.end(), [](const ObjectRecord& a, const ObjectRecord& b) {
        return a.boundingBox().x < b.boundingBox().x;
    });
    const Rect64 left = split[0].boundingBox();
    const Rect64 right = split[1].boundingBox();
    const Rect64 disc = merged[0].boundingBox();
    EXPECT_EQ(measurement(split[0], "area") + measurement(split[1], "area"), domedPixels);
    for (const ObjectRecord& object : split) {
        EXPECT_GE(measurement(object, "area"), 250.0);
        EXPECT_LE(measurement(object, "area"), 370.0);
    }
    EXPECT_EQ(left.x, disc.x);
    EXPECT_EQ(right.x + right.width, disc.x + disc.width);
    // The left object ends and the right one begins at the dividing column.
    for (const int64_t column : {left.x + left.width, right.x}) {
        EXPECT_GE(column, 48);
        EXPECT_LE(column, 52);
    }
}

TEST(NucleiChain, SeededCutFollowsTheIntensityValley) {
    // A disc of even intensity but for one darker column, x = 53, still above
    // the threshold; the seeds lie at x = 44 and 56, so halfway between them is
    // x = 50. The cut follows the dark column, not the halfway line.
    constexpr int64_t kValley = 53;
    const auto scene = ts::makeSyntheticScene(
        {{kSeedWidth, kSeedHeight, 0, 0}}, {slideio::DataType::DT_Float32}, [](int, int64_t x, int64_t y) {
            return !inDomedDisc(x, y) ? 0.0 : x == kValley ? 100.0 : 200.0;
        });
    const ts::EagerRun mask = ts::runEagerAll(scene, maskChain(), 128, 4);
    ASSERT_EQ(mask.objects.size(), 1u) << "the dark column is part of the mask";
    ts::AnchorSource membership = membershipOf(mask);
    ts::AnchorSource anchors([](int64_t x, int64_t y) -> int64_t {
        return y != kLeftDome.y ? -1 : x == kLeftDome.x ? 0 : x == kRightDome.x ? 1 : -1;
    });
    const std::vector<std::pair<std::string, TileRasterSource*>> rasters{{"mask", &membership}, {"seeds", &anchors}};
    const PipelineSpec spec = blobSeededChain(WatershedUnreached::Drop);

    const std::vector<ObjectRecord> reference = ts::runWithRasters(scene, spec, 128, rasters);
    ASSERT_EQ(reference.size(), 2u);
    for (const int32_t tile : {60, 37}) {
        expectSameObjects(reference, ts::runWithRasters(scene, spec, tile, rasters),
                          std::to_string(tile) + "-pixel tiles");
    }
    const bool leftFirst = reference[0].boundingBox().x < reference[1].boundingBox().x;
    const ObjectRecord& left = reference[leftFirst ? 0 : 1];
    const ObjectRecord& right = reference[leftFirst ? 1 : 0];
    // Both sides of the column are equally bright, and the tie goes to the left one.
    EXPECT_EQ(left.boundingBox().x + left.boundingBox().width - 1, kValley);
    EXPECT_EQ(right.boundingBox().x, kValley + 1);
    EXPECT_EQ(measurement(left, "area"),
              static_cast<double>(pixelsIn([](int64_t x, int64_t y) { return inDomedDisc(x, y) && x <= kValley; })));
    EXPECT_EQ(measurement(right, "area"),
              static_cast<double>(pixelsIn([](int64_t x, int64_t y) { return inDomedDisc(x, y) && x > kValley; })));
}

TEST(NucleiChain, UnseededAreaDroppedAndCounted) {
    const auto scene = seedingScene();
    const std::vector<ObjectRecord> seeds = ts::runEagerObjects(scene, blobSeedChain(), 128, 4);
    ASSERT_EQ(seeds.size(), 2u);
    const ts::EagerRun mask = ts::runEagerAll(scene, maskChain(), 128, 4);
    ts::AnchorSource membership = membershipOf(mask);
    ts::AnchorSource anchors = anchorsOf(seeds);
    const std::vector<std::pair<std::string, TileRasterSource*>> rasters{{"mask", &membership}, {"seeds", &anchors}};

    // Drop: the plain disc has no seed, so it is left out and its pixels counted.
    const int64_t plainPixels = pixelsIn(inPlainDisc);
    std::vector<ObjectRecord> reference; // of the 128-pixel tiles, the first
    for (const int32_t tile : {128, 60, 37}) {
        int64_t dropped = -1;
        const std::vector<ObjectRecord> objects = ts::runWithRasters(
            scene, blobSeededChain(WatershedUnreached::Drop), tile, rasters, 4, nullptr, nullptr, nullptr, &dropped);
        EXPECT_EQ(objects.size(), 2u) << tile << "-pixel tiles";
        for (const ObjectRecord& object : objects) {
            const Point64 anchor = object.geometry().anchor();
            EXPECT_TRUE(inDomedDisc(anchor.x, anchor.y)) << anchor.x << ", " << anchor.y;
        }
        EXPECT_EQ(dropped, plainPixels) << tile << "-pixel tiles";
        if (tile == 128) {
            reference = objects;
        } else {
            expectSameObjects(reference, objects, std::to_string(tile) + "-pixel tiles");
        }
    }

    // Fail: the run stops at a pixel of that disc.
    try {
        ts::runWithRasters(scene, blobSeededChain(WatershedUnreached::Fail), 128, rasters);
        ADD_FAILURE() << "nothing thrown";
    } catch (const ProcessorError& e) {
        const std::string message = e.cause() != nullptr && e.cause()[0] != '\0' ? e.cause() : e.what();
        EXPECT_NE(message.find("segment.watershed"), std::string::npos) << message;
        const std::string marker = "at level pixel (";
        const size_t at = message.find(marker);
        ASSERT_NE(at, std::string::npos) << message;
        // "<x>, <y>)" follows.
        char* end = nullptr;
        const int64_t x = std::strtoll(message.c_str() + at + marker.size(), &end, 10);
        ASSERT_EQ(std::string(end, 2), ", ") << message;
        const int64_t y = std::strtoll(end + 2, &end, 10);
        ASSERT_EQ(*end, ')') << message;
        EXPECT_TRUE(inPlainDisc(x, y)) << message;
    }
}
