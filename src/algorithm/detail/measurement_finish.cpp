// Requirements: UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-SEG-7, UR-SEG-10, UR-SEG-11
#include "detail/measurement_finish.hpp"
#include "detail/measurement_kinds.hpp"
#include "detail/ring_simplify.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

// Fills @p points with a ring's vertices, reusing its storage from ring to ring.
void readRing(const Polygon& polygon, int32_t ring, std::vector<Point64>& points) {
    points.resize(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
}

// The area-weighted centroid, outer rings positive and holes negative whatever
// their orientation; the mean of ring 0's vertices when the area is 0, as
// Polygon::centroid() does. Sums are taken relative to the anchor, so the
// shoelace products stay within double's exact integer range at level-0
// coordinates of large slides.
void centroidOf(const Polygon& polygon, double& cx, double& cy) {
    const Point64 anchor = polygon.anchor();
    const double ax = static_cast<double>(anchor.x);
    const double ay = static_cast<double>(anchor.y);
    double twiceArea = 0.0;
    double sumX = 0.0;
    double sumY = 0.0;
    std::vector<Point64> points;
    for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
        readRing(polygon, ring, points);
        double a = 0.0;
        double x = 0.0;
        double y = 0.0;
        for (size_t i = 0; i < points.size(); ++i) {
            const Point64& p0 = points[i];
            const Point64& p1 = points[(i + 1) % points.size()];
            const double x0 = static_cast<double>(p0.x - anchor.x);
            const double y0 = static_cast<double>(p0.y - anchor.y);
            const double x1 = static_cast<double>(p1.x - anchor.x);
            const double y1 = static_cast<double>(p1.y - anchor.y);
            const double cross = x0 * y1 - x1 * y0;
            a += cross;
            x += (x0 + x1) * cross;
            y += (y0 + y1) * cross;
        }
        if ((a < 0.0) != polygon.ringIsHole(ring)) {
            a = -a;
            x = -x;
            y = -y;
        }
        twiceArea += a;
        sumX += x;
        sumY += y;
    }
    if (twiceArea != 0.0) {
        cx = sumX / (3.0 * twiceArea) + ax;
        cy = sumY / (3.0 * twiceArea) + ay;
        return;
    }
    cx = 0.0;
    cy = 0.0;
    if (polygon.ringCount() == 0) {
        return;
    }
    readRing(polygon, 0, points);
    for (const Point64& p : points) {
        cx += static_cast<double>(p.x - anchor.x);
        cy += static_cast<double>(p.y - anchor.y);
    }
    cx = cx / static_cast<double>(points.size()) + ax;
    cy = cy / static_cast<double>(points.size()) + ay;
}

// Sets a geometric measurement in pixels and, when the scene is calibrated, in
// micrometres; or removes both when its kind is not selected.
void setGeometric(MeasurementSet& set, bool selected, const char* name, double value, double scale,
                  MeasurementUnit unit, const char* calibratedSuffix, MeasurementUnit calibratedUnit) {
    const std::string calibrated = std::string(name) + calibratedSuffix;
    if (!selected) {
        set.remove(name);
        set.remove(calibrated.c_str());
        return;
    }
    set.set(name, value, unit);
    if (scale > 0.0) {
        set.set(calibrated.c_str(), value * scale, calibratedUnit);
    } else {
        set.remove(calibrated.c_str());
    }
}

bool endsWith(const std::string& text, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

// The area of one ring, in square pixels: the shoelace sum relative to the
// ring's first vertex, in double, so it is exact for any ring of a valid polygon.
double ringArea(const std::vector<Point64>& points) {
    double twice = 0.0;
    for (size_t i = 0; i < points.size(); ++i) {
        const Point64& p0 = points[i];
        const Point64& p1 = points[(i + 1) % points.size()];
        twice += static_cast<double>(p0.x - points[0].x) * static_cast<double>(p1.y - points[0].y) -
                 static_cast<double>(p1.x - points[0].x) * static_cast<double>(p0.y - points[0].y);
    }
    return std::fabs(twice) / 2.0;
}

} // namespace

void checkMeasuredPlaneCount(const char* operation, int32_t inputPlaneCount) {
    static_assert(kMaxMeasuredPlanes == 3, "the message spells the limit");
    if (inputPlaneCount > 1 + kMaxMeasuredPlanes) {
        throw InvalidArgumentError(
            (std::string(operation) + ": measures at most three channels besides the one it segments").c_str());
    }
}

bool parseMeasurementSelection(const char* text, MeasurementSelection& selection) {
    MeasurementSelection parsed;
    const std::string all = text == nullptr ? std::string() : std::string(text);
    if (!all.empty()) {
        size_t begin = 0;
        for (;;) {
            const size_t end = all.find(',', begin);
            const std::string item = all.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
            int32_t kind = 0;
            while (kind < kMeasurementKindCount && item != kMeasurementKindSpellings[kind]) {
                ++kind;
            }
            if (kind == kMeasurementKindCount) {
                return false;
            }
            parsed.add(static_cast<MeasurementKind>(kind));
            if (end == std::string::npos) {
                break;
            }
            begin = end + 1;
        }
    }
    selection = std::move(parsed);
    return true;
}

std::string formatMeasurementSelection(const MeasurementSelection& selection) {
    std::string text;
    for (int32_t kind = 0; kind < kMeasurementKindCount; ++kind) {
        if (selection.contains(static_cast<MeasurementKind>(kind))) {
            text += (text.empty() ? "" : ",");
            text += kMeasurementKindSpellings[kind];
        }
    }
    return text;
}

MeasurementPlan::MeasurementPlan(const MeasurementSelection& selection, double minimumAreaPx,
                                 double maximumAreaPx, bool keepHoles, const OutlineRules& outline)
    : area_(selection.contains(MeasurementKind::Area)),
      perimeter_(selection.contains(MeasurementKind::Perimeter)),
      centroid_(selection.contains(MeasurementKind::Centroid)),
      boundingBox_(selection.contains(MeasurementKind::BoundingBox)),
      shape_(selection.contains(MeasurementKind::Shape)),
      mean_(selection.contains(MeasurementKind::IntensityMean)),
      stddev_(selection.contains(MeasurementKind::IntensityStdDev)),
      minimum_(selection.contains(MeasurementKind::IntensityMin)),
      maximum_(selection.contains(MeasurementKind::IntensityMax)),
      planeMean_(selection.contains(MeasurementKind::PlaneMean)),
      integrated_(selection.contains(MeasurementKind::IntensityIntegrated)), minimumAreaPx_(minimumAreaPx),
      maximumAreaPx_(maximumAreaPx), keepHoles_(keepHoles), outline_(outline) {}

bool MeasurementPlan::finish(ObjectRecord& record, const ObjectFinishContext& context) const {
    MeasurementSet& set = record.measurements();

    if (!keepHoles_) {
        const Polygon& geometry = record.geometry();
        bool hasHole = false;
        for (int32_t ring = 0; ring < geometry.ringCount(); ++ring) {
            hasHole = hasHole || geometry.ringIsHole(ring);
        }
        if (hasHole) {
            Polygon outer;
            std::vector<Point64> points;
            for (int32_t ring = 0; ring < geometry.ringCount(); ++ring) {
                if (!geometry.ringIsHole(ring)) {
                    readRing(geometry, ring, points);
                    outer.addRing(points.data(), static_cast<int64_t>(points.size()), false);
                }
            }
            record.setGeometry(outer);
            set.set("area", outer.area(), MeasurementUnit::SquarePixels);
            set.set("perimeter", outer.perimeter(), MeasurementUnit::Pixels);
        }
    }
    // The object's area after its own hole removal and before simplification:
    // what the hole bound is applied to, so simplification cannot lift the island
    // of a removed hole past it. Negative when the hole bound is not in force.
    double areaBeforeSimplification = -1.0;
    if (keepHoles_ && (outline_.minimumHoleAreaPx > 0 || outline_.simplifyTolerancePx > 0.0)) {
        bool changed = false;
        if (outline_.simplifyTolerancePx > 0.0 && !(std::isfinite(context.levelScale) && context.levelScale > 0.0)) {
            throw InternalError("levelScale must be finite and positive");
        }
        if (outline_.minimumHoleAreaPx > 0) {
            // Holes below the bound go; a tissue island inside one is smaller
            // still, and the hole bound below discards it.
            const Polygon& source = record.geometry();
            std::vector<Point64> points;
            std::vector<bool> keep(static_cast<size_t>(source.ringCount()), true);
            bool anyRemoved = false;
            for (int32_t ring = 0; ring < source.ringCount(); ++ring) {
                if (source.ringIsHole(ring)) {
                    readRing(source, ring, points);
                    if (ringArea(points) < static_cast<double>(outline_.minimumHoleAreaPx)) {
                        keep[static_cast<size_t>(ring)] = false;
                        anyRemoved = true;
                    }
                }
            }
            if (anyRemoved) {
                Polygon reduced;
                for (int32_t ring = 0; ring < source.ringCount(); ++ring) {
                    if (keep[static_cast<size_t>(ring)]) {
                        readRing(source, ring, points);
                        reduced.addRing(points.data(), static_cast<int64_t>(points.size()), source.ringIsHole(ring));
                    }
                }
                record.setGeometry(reduced);
                changed = true;
            }
        }
        if (outline_.minimumHoleAreaPx > 0) {
            areaBeforeSimplification = record.geometry().area();
        }
        if (outline_.simplifyTolerancePx > 0.0) {
            record.setGeometry(simplifyPolygon(record.geometry(), outline_.simplifyTolerancePx * context.levelScale));
            changed = true;
        }
        if (changed) {
            set.set("area", record.geometry().area(), MeasurementUnit::SquarePixels);
            set.set("perimeter", record.geometry().perimeter(), MeasurementUnit::Pixels);
        }
    }
    const Polygon& geometry = record.geometry();

    Measurement found;
    const double area = set.find("area", found) ? found.value() : geometry.area();
    if ((minimumAreaPx_ > 0.0 && area < minimumAreaPx_) || (maximumAreaPx_ > 0.0 && area > maximumAreaPx_)) {
        return false;
    }
    if (areaBeforeSimplification >= 0.0 && areaBeforeSimplification < static_cast<double>(outline_.minimumHoleAreaPx)) {
        return false;
    }
    const double perimeter = set.find("perimeter", found) ? found.value() : geometry.perimeter();

    const double s = std::isfinite(context.pixelSizeMicrons) && context.pixelSizeMicrons > 0.0
                         ? context.pixelSizeMicrons
                         : 0.0;
    setGeometric(set, area_, "area", area, s * s, MeasurementUnit::SquarePixels, ".um2",
                 MeasurementUnit::SquareMicrometres);
    setGeometric(set, perimeter_, "perimeter", perimeter, s, MeasurementUnit::Pixels, ".um",
                 MeasurementUnit::Micrometres);

    double cx = 0.0;
    double cy = 0.0;
    if (centroid_) {
        centroidOf(geometry, cx, cy);
    }
    setGeometric(set, centroid_, "centroid.x", cx, s, MeasurementUnit::Pixels, ".um", MeasurementUnit::Micrometres);
    setGeometric(set, centroid_, "centroid.y", cy, s, MeasurementUnit::Pixels, ".um", MeasurementUnit::Micrometres);

    const Rect64 box = geometry.boundingBox();
    setGeometric(set, boundingBox_, "boundingBox.x", static_cast<double>(box.x), s, MeasurementUnit::Pixels, ".um",
                 MeasurementUnit::Micrometres);
    setGeometric(set, boundingBox_, "boundingBox.y", static_cast<double>(box.y), s, MeasurementUnit::Pixels, ".um",
                 MeasurementUnit::Micrometres);
    setGeometric(set, boundingBox_, "boundingBox.width", static_cast<double>(box.width), s,
                 MeasurementUnit::Pixels, ".um", MeasurementUnit::Micrometres);
    setGeometric(set, boundingBox_, "boundingBox.height", static_cast<double>(box.height), s,
                 MeasurementUnit::Pixels, ".um", MeasurementUnit::Micrometres);

    // Shape figures are ratios of the uncalibrated values above, so they carry no
    // micrometre variant. An object with no area or no box has no shape: neither
    // name is set on it, where a 0 would read as the most compact object possible.
    const double boxPerimeter = 2.0 * (static_cast<double>(box.width) + static_cast<double>(box.height));
    if (shape_ && area > 0.0 && boxPerimeter > 0.0) {
        set.set("compactness", perimeter / std::sqrt(area), MeasurementUnit::Dimensionless);
        set.set("smoothness", perimeter / boxPerimeter, MeasurementUnit::Dimensionless);
    } else {
        set.remove("compactness");
        set.remove("smoothness");
    }

    // Intensity names are per channel and plane means per plane, so the
    // unselected ones are found by name.
    std::vector<std::string> unselected;
    for (int32_t i = 0; i < set.count(); ++i) {
        const std::string name = set.at(i).name();
        if (name.compare(0, 6, "plane.") == 0) {
            if ((!planeMean_ && endsWith(name, ".mean")) || (!integrated_ && endsWith(name, ".integrated"))) {
                unselected.push_back(name);
            }
            continue;
        }
        if (name.compare(0, 10, "intensity.") != 0) {
            continue;
        }
        if ((!mean_ && endsWith(name, ".mean")) || (!stddev_ && endsWith(name, ".stddev")) ||
            (!minimum_ && endsWith(name, ".min")) || (!maximum_ && endsWith(name, ".max")) ||
            (!integrated_ && endsWith(name, ".integrated"))) {
            unselected.push_back(name);
        }
    }
    for (const std::string& name : unselected) {
        set.remove(name.c_str());
    }
    return true;
}

} // namespace slideio::processor::detail
