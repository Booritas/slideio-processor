// Requirements: UR-SEG-4, UR-SEG-10, UR-QA-2
// Real-slide check of segment.tissue_detect's outline simplification. It skips
// unless SLIDEIO_TISSUE_REAL_SLIDE names a readable slide file (the driver comes
// from SLIDEIO_TISSUE_REAL_SLIDE_DRIVER, GDAL when unset); the path is given only
// through the environment. SLIDEIO_TISSUE_REAL_TOLERANCES, a comma-separated list
// such as 8,64, adds timed runs at those tolerances (hole bound 256, tile 256).
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <algorithm/support/polygon_validity.hpp>
#include <detail/ring_simplify.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

std::string environment(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return std::string();
    }
    std::string text(value);
    std::free(value);
    return text;
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}

double secondsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

int64_t vertexCount(const Polygon& polygon) {
    int64_t n = 0;
    for (int32_t r = 0; r < polygon.ringCount(); ++r) {
        n += polygon.ringPointCount(r);
    }
    return n;
}

int32_t holeCount(const Polygon& polygon) {
    int32_t n = 0;
    for (int32_t r = 0; r < polygon.ringCount(); ++r) {
        n += polygon.ringIsHole(r) ? 1 : 0;
    }
    return n;
}

bool sameRings(const Polygon& a, const Polygon& b) {
    if (a.ringCount() != b.ringCount()) {
        return false;
    }
    for (int32_t r = 0; r < a.ringCount(); ++r) {
        if (a.ringIsHole(r) != b.ringIsHole(r) || a.ringPointCount(r) != b.ringPointCount(r)) {
            return false;
        }
        std::vector<Point64> pa(static_cast<size_t>(a.ringPointCount(r)));
        std::vector<Point64> pb(pa.size());
        a.ringPoints(r, pa.data(), static_cast<int64_t>(pa.size()));
        b.ringPoints(r, pb.data(), static_cast<int64_t>(pb.size()));
        if (!std::equal(pa.begin(), pa.end(), pb.begin())) {
            return false;
        }
    }
    return true;
}

struct Totals {
    int64_t objects = 0;
    int64_t vertices = 0;
    int64_t largestVertices = 0;
    int32_t largestHoles = 0;
};

Totals totalsOf(const std::vector<ObjectRecord>& objects) {
    Totals t;
    t.objects = static_cast<int64_t>(objects.size());
    for (const ObjectRecord& o : objects) {
        const int64_t n = vertexCount(o.geometry());
        t.vertices += n;
        if (n > t.largestVertices) {
            t.largestVertices = n;
            t.largestHoles = holeCount(o.geometry());
        }
    }
    return t;
}

PipelineSpec specOf(const TissueDetectParameters& parameters) {
    PipelineSpec spec;
    spec.analysisLevel(0).then(makeTissueDetect(parameters));
    return spec;
}

struct TimedResult {
    std::vector<ObjectRecord> objects;
    double seconds = 0.0;
};

TimedResult timedRun(const std::shared_ptr<slideio::Scene>& scene, const TissueDetectParameters& parameters,
             int32_t tile) {
    TimedResult run;
    const auto start = std::chrono::steady_clock::now();
    run.objects = ts::runEagerObjects(scene, specOf(parameters), tile, 4);
    run.seconds = secondsSince(start);
    return run;
}

void report(const char* label, const TimedResult& run, int32_t tile) {
    const Totals t = totalsOf(run.objects);
    std::cout << "TissueSimplifyReal: " << label << ", tile " << tile << ": " << t.objects << " objects, "
              << t.vertices << " vertices, largest " << t.largestVertices << " vertices with "
              << t.largestHoles << " holes, " << run.seconds << " s\n"
              << std::flush;
}

} // namespace

// Runs segment.tissue_detect at its defaults and with tolerance 1 and hole bound
// 256, at tiles 256 and 1024 and 4 workers, over level 0 of the slide. The
// simplified outlines are valid, every object in both runs keeps its anchor
// (and so its id), and the simplified objects do not depend on the tile size.
TEST(TissueSimplifyReal, SlideFromEnvironment) {
    const std::string path = environment("SLIDEIO_TISSUE_REAL_SLIDE");
    if (path.empty()) {
        GTEST_SKIP() << "set SLIDEIO_TISSUE_REAL_SLIDE to a slide file to check tissue simplification on real tissue";
    }
    std::string driver = environment("SLIDEIO_TISSUE_REAL_SLIDE_DRIVER");
    if (driver.empty()) {
        driver = "GDAL";
    }
    std::shared_ptr<slideio::Scene> scene;
    try {
        scene = slideio::openSlide(path, driver)->getScene(0);
    } catch (const std::exception&) {
        ADD_FAILURE() << "cannot open the slide named by SLIDEIO_TISSUE_REAL_SLIDE";
        return;
    }

    const TissueDetectParameters defaults;
    const TissueDetectParameters simplified = TissueDetectParameters().simplifyTolerancePx(1.0).minimumHoleAreaPx(256);

    const TimedResult plain256 = timedRun(scene, defaults, 256);
    const TimedResult plain1024 = timedRun(scene, defaults, 1024);
    const TimedResult simple256 = timedRun(scene, simplified, 256);
    const TimedResult simple1024 = timedRun(scene, simplified, 1024);
    report("default", plain256, 256);
    report("default", plain1024, 1024);
    report("simplified", simple256, 256);
    report("simplified", simple1024, 1024);

    const Totals plainTotals = totalsOf(plain256.objects);
    const Totals simpleTotals = totalsOf(simple256.objects);
    const double finishSeconds = simple256.seconds - plain256.seconds;
    std::cout << "TissueSimplifyReal: wall time difference simplified - default at tile 256: " << finishSeconds
              << " s (default " << plain256.seconds << " s)\n"
              << std::flush;
    RecordProperty("default_vertices", std::to_string(plainTotals.vertices));
    RecordProperty("default_largest_vertices", std::to_string(plainTotals.largestVertices));
    RecordProperty("simplified_vertices", std::to_string(simpleTotals.vertices));
    RecordProperty("simplified_largest_vertices", std::to_string(simpleTotals.largestVertices));
    RecordProperty("default_seconds", std::to_string(plain256.seconds));
    RecordProperty("simplified_seconds", std::to_string(simple256.seconds));
    RecordProperty("finish_step_seconds", std::to_string(finishSeconds));

    // Time the simplifier alone on the largest default-run polygon (holes kept).
    const ObjectRecord* largest = nullptr;
    for (const ObjectRecord& o : plain256.objects) {
        if (largest == nullptr || vertexCount(o.geometry()) > vertexCount(largest->geometry())) {
            largest = &o;
        }
    }
    if (largest != nullptr) {
        const auto start = std::chrono::steady_clock::now();
        const Polygon out = detail::simplifyPolygon(largest->geometry(), 1.0);
        std::cout << "TissueSimplifyReal: simplifyPolygon alone on the largest default polygon, tolerance 1: "
                  << secondsSince(start) << " s, " << vertexCount(largest->geometry()) << " -> "
                  << vertexCount(out) << " vertices\n"
                  << std::flush;
    }

    // Optional extra tolerances: timed, and every outline checked for validity.
    const std::string extra = environment("SLIDEIO_TISSUE_REAL_TOLERANCES");
    for (size_t begin = 0; !extra.empty() && begin <= extra.size();) {
        size_t end = extra.find(',', begin);
        if (end == std::string::npos) {
            end = extra.size();
        }
        const double tolerance = std::atof(extra.substr(begin, end - begin).c_str());
        begin = end + 1;
        if (!(tolerance > 0.0 && tolerance <= 64.0)) {
            continue;
        }
        const TimedResult run =
            timedRun(scene, TissueDetectParameters().simplifyTolerancePx(tolerance).minimumHoleAreaPx(256), 256);
        report(("tolerance " + std::to_string(tolerance) + ", hole bound 256").c_str(), run, 256);
        std::cout << "TissueSimplifyReal: wall time difference to default at tile 256: "
                  << run.seconds - plain256.seconds << " s\n"
                  << std::flush;
        if (largest != nullptr) {
            const auto start = std::chrono::steady_clock::now();
            const Polygon out = detail::simplifyPolygon(largest->geometry(), tolerance);
            std::cout << "TissueSimplifyReal: simplifyPolygon alone on the largest default polygon, tolerance "
                      << tolerance << ": " << secondsSince(start) << " s, " << vertexCount(largest->geometry())
                      << " -> " << vertexCount(out) << " vertices\n"
                      << std::flush;
        }
        for (size_t i = 0; i < run.objects.size(); ++i) {
            std::string why;
            EXPECT_TRUE(testsupport::polygonIsValid(run.objects[i].geometry(), &why))
                << "object " << i << " at tolerance " << tolerance << ": " << why;
        }
    }

    ASSERT_FALSE(simple256.objects.empty());
    EXPECT_LE(simpleTotals.vertices, plainTotals.vertices);

    // Every simplified outline is valid.
    for (size_t i = 0; i < simple256.objects.size(); ++i) {
        std::string why;
        EXPECT_TRUE(testsupport::polygonIsValid(simple256.objects[i].geometry(), &why))
            << "simplified object " << i << ": " << why;
    }

    // Objects present in both runs keep their anchor.
    std::map<ObjectId, const ObjectRecord*> plainById;
    for (const ObjectRecord& o : plain256.objects) {
        plainById[o.id()] = &o;
    }
    int64_t matched = 0;
    for (size_t i = 0; i < simple256.objects.size(); ++i) {
        const ObjectRecord& o = simple256.objects[i];
        const auto it = plainById.find(o.id());
        if (it == plainById.end()) {
            continue;
        }
        ++matched;
        const Point64 a = it->second->geometry().anchor();
        const Point64 b = o.geometry().anchor();
        EXPECT_TRUE(a.x == b.x && a.y == b.y) << "anchor changed for simplified object " << i;
    }
    std::cout << "TissueSimplifyReal: " << matched << " of " << simple256.objects.size()
              << " simplified objects are also in the default run\n"
              << std::flush;
    EXPECT_GT(matched, 0);

    // No tile dependence: objects at both tile sizes are identical.
    ASSERT_EQ(simple256.objects.size(), simple1024.objects.size());
    for (size_t i = 0; i < simple256.objects.size(); ++i) {
        EXPECT_TRUE(simple256.objects[i].id() == simple1024.objects[i].id()) << "simplified object " << i;
        EXPECT_TRUE(sameRings(simple256.objects[i].geometry(), simple1024.objects[i].geometry()))
            << "simplified object " << i << " differs between tile sizes";
        EXPECT_EQ(simple256.objects[i].measurements().count(), simple1024.objects[i].measurements().count());
    }
    ASSERT_EQ(plain256.objects.size(), plain1024.objects.size());
    for (size_t i = 0; i < plain256.objects.size(); ++i) {
        EXPECT_TRUE(sameRings(plain256.objects[i].geometry(), plain1024.objects[i].geometry()))
            << "default object " << i << " differs between tile sizes";
    }
}
