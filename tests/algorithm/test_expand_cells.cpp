// Requirements: UR-SEG-5, UR-SEG-12, UR-SEG-16, UR-SEG-17, UR-QA-2
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <algorithm/support/layout.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "segment.expand_cells";

using ts::Layout;
using ts::Shape;

std::string jsonOf(const OperationParameters& parameters) {
    std::string text(static_cast<size_t>(parameters.toJson(nullptr, 0)) + 1, '\0');
    parameters.toJson(&text[0], static_cast<int32_t>(text.size()));
    text.resize(text.size() - 1);
    return text;
}

// The message of what @p run throws; empty when it throws nothing.
std::string failureOf(const std::function<void()>& run) {
    try {
        run();
    } catch (const ProcessorError& e) {
        return e.what();
    }
    return std::string();
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

double measurement(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m) ? m.value() : std::numeric_limits<double>::quiet_NaN();
}

Shape disc(int64_t cx, int64_t cy, int64_t r) {
    Shape shape;
    shape.discs = {{cx, cy, r}};
    return shape;
}

Shape rect(int64_t x, int64_t y, int64_t width, int64_t height) {
    Shape shape;
    shape.rects = {{x, y, width, height}};
    return shape;
}

ExpandCellsParameters cellParameters(int32_t radius, int32_t size) {
    return ExpandCellsParameters().nuclei("nuclei").radiusPx(radius).maximumNucleusSizePx(size);
}

using Rasters = std::vector<std::pair<std::string, TileRasterSource*>>;

// The cells of one run and their provenance tags, in id order.
struct Cells {
    std::vector<ObjectRecord> objects;
    std::vector<int64_t> provenance;
    ts::RefinementCounts counts;
};

Cells run(const Layout& layout, const ExpandCellsParameters& parameters, const Rasters& rasters, int32_t tileSize) {
    PipelineSpec spec;
    spec.then(makeExpandCells(parameters));
    Cells result;
    result.objects =
        ts::runWithRasters(layout.scene(), spec, tileSize, rasters, 4, &result.provenance, nullptr, &result.counts);
    return result;
}

// The level pixels, row-major indices, whose centres an object's polygon holds.
std::set<int64_t> pixelsOf(const ObjectRecord& object, int64_t width) {
    std::set<int64_t> pixels;
    const Rect64 box = object.geometry().boundingBox();
    for (int64_t y = box.y; y < box.y + box.height; ++y) {
        for (int64_t x = box.x; x < box.x + box.width; ++x) {
            if (object.geometry().contains(Point64{x, y})) {
                pixels.insert(y * width + x);
            }
        }
    }
    return pixels;
}

// The brute-force cells, read from the design alone: per level pixel, the
// shape whose cell holds it, or -1. A shape is a nucleus grown when its box
// is at most @p size on both sides; its pixels are its own. Any other pixel is
// blocked when it belongs to an oversize shape or @p blocked says so, and
// otherwise belongs to the nucleus pixel nearest to it within @p radius, ties
// to the smaller column, then the smaller row. A cell is the 4-connected set of
// its nucleus's pixels holding the nucleus's anchor pixel.
std::vector<int32_t> referenceCells(const Layout& layout, int64_t radius, int64_t size,
                                    const std::function<bool(int64_t, int64_t)>& blocked) {
    const int64_t width = layout.width();
    const int64_t height = layout.height();
    std::vector<bool> grown(static_cast<size_t>(layout.shapeCount()));
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const Rect64 box = layout.box(s);
        grown[static_cast<size_t>(s)] = box.width <= size && box.height <= size;
    }
    const auto grownAt = [&](int64_t x, int64_t y) {
        const int32_t s = layout.shapeAt(x, y);
        return s >= 0 && grown[static_cast<size_t>(s)] ? s : -1;
    };
    std::vector<int32_t> owner(static_cast<size_t>(width * height), -1);
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            int32_t& own = owner[static_cast<size_t>(y * width + x)];
            if (grownAt(x, y) >= 0) {
                own = grownAt(x, y);
                continue;
            }
            if (layout.shapeAt(x, y) >= 0 || blocked(x, y)) {
                continue;
            }
            std::tuple<int64_t, int64_t, int64_t> best{std::numeric_limits<int64_t>::max(), 0, 0};
            for (int64_t sy = y - radius; sy <= y + radius; ++sy) {
                for (int64_t sx = x - radius; sx <= x + radius; ++sx) {
                    const int64_t d2 = (sx - x) * (sx - x) + (sy - y) * (sy - y);
                    if (d2 > radius * radius || grownAt(sx, sy) < 0) {
                        continue;
                    }
                    const std::tuple<int64_t, int64_t, int64_t> candidate{d2, sx, sy};
                    if (candidate < best) {
                        best = candidate;
                        own = grownAt(sx, sy);
                    }
                }
            }
        }
    }
    std::vector<int32_t> cell(owner.size(), -1);
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        if (!grown[static_cast<size_t>(s)]) {
            continue;
        }
        const int64_t anchor = layout.anchor(s);
        std::vector<std::pair<int64_t, int64_t>> stack{{anchor & ((int64_t(1) << 31) - 1), anchor >> 31}};
        while (!stack.empty()) {
            const auto [x, y] = stack.back();
            stack.pop_back();
            if (x < 0 || y < 0 || x >= width || y >= height) {
                continue;
            }
            const size_t i = static_cast<size_t>(y * width + x);
            if (owner[i] != s || cell[i] == s) {
                continue;
            }
            cell[i] = s;
            stack.insert(stack.end(), {{x + 1, y}, {x - 1, y}, {x, y + 1}, {x, y - 1}});
        }
    }
    return cell;
}

// The brute-force membrane of @p shape's cell, read from the design alone: the
// cell's pixels in @p reference, as row-major indices, that are not its
// nucleus's and have a pixel outside the cell, or beyond the level, within
// dx^2 + dy^2 <= width^2 + width, which for integers is (width + 1/2)^2.
std::set<int64_t> referenceBand(const std::vector<int32_t>& reference, const Layout& layout, int32_t shape,
                                int32_t width) {
    const auto inCell = [&](int64_t x, int64_t y) {
        return x >= 0 && y >= 0 && x < layout.width() && y < layout.height() &&
               reference[static_cast<size_t>(y * layout.width() + x)] == shape;
    };
    const int64_t reach = width;
    std::set<int64_t> band;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (!inCell(x, y) || layout.shapeAt(x, y) == shape) {
                continue;
            }
            for (int64_t dy = -reach; dy <= reach; ++dy) {
                for (int64_t dx = -reach; dx <= reach; ++dx) {
                    if (dx * dx + dy * dy <= reach * reach + reach && !inCell(x + dx, y + dy)) {
                        band.insert(y * layout.width() + x);
                    }
                }
            }
        }
    }
    return band;
}

// Expects the run's cells to be @p reference's, pixel for pixel: one object
// per grown shape, tagged with its anchor, whose area is its pixel count.
void expectCells(const Layout& layout, const std::vector<int32_t>& reference, const Cells& cells,
                 const std::string& label) {
    std::vector<std::set<int64_t>> want(static_cast<size_t>(layout.shapeCount()));
    for (size_t i = 0; i < reference.size(); ++i) {
        if (reference[i] >= 0) {
            want[static_cast<size_t>(reference[i])].insert(static_cast<int64_t>(i));
        }
    }
    size_t expected = 0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        if (want[static_cast<size_t>(s)].empty()) {
            continue;
        }
        ++expected;
        const auto tagged = std::find(cells.provenance.begin(), cells.provenance.end(), layout.anchor(s));
        ASSERT_NE(tagged, cells.provenance.end()) << label << ": no cell of shape " << s;
        const ObjectRecord& object = cells.objects[static_cast<size_t>(tagged - cells.provenance.begin())];
        const std::set<int64_t> got = pixelsOf(object, layout.width());
        EXPECT_EQ(got, want[static_cast<size_t>(s)]) << label << ": shape " << s;
        EXPECT_EQ(measurement(object, "area"), static_cast<double>(got.size())) << label << ": shape " << s;
    }
    EXPECT_EQ(cells.objects.size(), expected) << label;
    EXPECT_EQ(cells.provenance.size(), cells.objects.size()) << label;
}

// A Float32 raster: value(x, y) at each level pixel, as AnchorSource fills its
// integer ones.
class FloatSource : public TileRasterSource {
public:
    explicit FloatSource(std::function<float(int64_t, int64_t)> value) : value_(std::move(value)) {}

    void fillTile(BlockView& out) override {
        const Rect64 rect = out.slideRect();
        const double pixelW = static_cast<double>(rect.width) / static_cast<double>(out.width());
        const double pixelH = static_cast<double>(rect.height) / static_cast<double>(out.height());
        const int64_t originX = std::llround(static_cast<double>(rect.x) / pixelW);
        const int64_t originY = std::llround(static_cast<double>(rect.y) / pixelH);
        for (int64_t y = 0; y < out.height(); ++y) {
            auto* row = static_cast<uint8_t*>(out.planeData(0)) + y * out.planeRowStrideBytes(0);
            for (int64_t x = 0; x < out.width(); ++x) {
                const float v = value_(originX + x, originY + y);
                std::memcpy(row + x * static_cast<int64_t>(sizeof v), &v, sizeof v);
            }
        }
    }
    DataType planeType() const override { return DataType::Float32; }
    int32_t planeCount() const override { return 1; }

private:
    std::function<float(int64_t, int64_t)> value_;
};

// The tile sizes every growth test runs at: the whole 160 x 100 level in one
// tile, and tiles smaller than the halo (100 at radius 10 and size 40).
constexpr int32_t kTileSizes[] = {256, 48, 32};

const auto kNothingBlocked = [](int64_t, int64_t) { return false; };

} // namespace

TEST(ExpandCells, ParametersRoundTripByNameAndTyped) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    ASSERT_TRUE(catalog.isRegistered(kName));

    // The required keys only, typed.
    const OperationPtr plain = makeExpandCells(cellParameters(4, 16));
    const OperationParameters& p = plain->parameters();
    EXPECT_STREQ(p.getString("nuclei", nullptr), "nuclei");
    int64_t value = 0;
    EXPECT_TRUE(p.getInt("radiusPx", value));
    EXPECT_EQ(value, 4);
    EXPECT_TRUE(p.getInt("maximumNucleusSizePx", value));
    EXPECT_EQ(value, 16);
    EXPECT_STREQ(p.getString("limit", nullptr), "");
    bool edges = false;
    EXPECT_TRUE(p.getBool("containsEdges", edges));
    EXPECT_TRUE(edges);
    EXPECT_STREQ(p.getString("measurements", nullptr),
                 "Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape");
    EXPECT_EQ(p.getString("targetLayer", nullptr), nullptr);
    EXPECT_STREQ(plain->name(), kName);
    EXPECT_EQ(plain->arity(), ChannelArity::Joint);
    EXPECT_TRUE(plain->requiresUniformTypes());
    EXPECT_TRUE(plain->producesObjects());
    EXPECT_FALSE(plain->objectsAreEightConnected());
    EXPECT_EQ(plain->outputType(DataType::Float32), DataType::Int32);
    EXPECT_EQ(plain->outputPlaneCount(3), 1);
    const std::string planes = failureOf([&plain] { plain->outputPlaneCount(4); });
    EXPECT_TRUE(contains(planes, kName) && contains(planes, "one to three planes") && contains(planes, "has 4"))
        << planes;
    EXPECT_THROW(plain->outputPlaneCount(0), InvalidArgumentError);
    EXPECT_EQ(plain->halo().left, 2 * 16 + 2 * 4);
    EXPECT_EQ(plain->halo().top, 2 * 16 + 2 * 4);
    EXPECT_EQ(plain->halo().right, 2 * 16 + 2 * 4);
    EXPECT_EQ(plain->halo().bottom, 2 * 16 + 2 * 4);
    EXPECT_STREQ(plain->provenanceBinding(), "nuclei");
    EXPECT_EQ(plain->provenanceEdge(), EmitEdge::Contains);
    EXPECT_EQ(plain->workingSetBytesPerLevelPixel(), 509);
    EXPECT_EQ(plain->workingSetBytesPerTile(), 16384);
    EXPECT_EQ(jsonOf(catalog.create(kName, p)->parameters()), jsonOf(p));
    // The same by name from the three required keys.
    EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters()
                                                .setString("nuclei", "nuclei")
                                                .setInt("radiusPx", 4)
                                                .setInt("maximumNucleusSizePx", 16))
                         ->parameters()),
              jsonOf(p));

    // Every key set, typed; created again by name from its parameters.
    const OperationPtr op = makeExpandCells(ExpandCellsParameters()
                                                .nuclei("nuclei")
                                                .radiusPx(12)
                                                .maximumNucleusSizePx(30)
                                                .limit("tissue")
                                                .containsEdges(false)
                                                .measurements(MeasurementSelection::geometryOnly())
                                                .targetLayer("cells"));
    EXPECT_STREQ(op->parameters().getString("limit", nullptr), "tissue");
    EXPECT_STREQ(op->parameters().getString("targetLayer", nullptr), "cells");
    EXPECT_STREQ(op->provenanceBinding(), "nuclei");
    EXPECT_EQ(op->provenanceEdge(), EmitEdge::NoEdge);
    EXPECT_EQ(op->halo().left, 2 * 30 + 2 * 12);
    const OperationPtr again = catalog.create(kName, op->parameters());
    EXPECT_EQ(jsonOf(again->parameters()), jsonOf(op->parameters()));
    EXPECT_EQ(again->halo().left, op->halo().left);
    EXPECT_EQ(again->provenanceEdge(), EmitEdge::NoEdge);

    // An empty limit clears it.
    const OperationPtr cleared = makeExpandCells(cellParameters(4, 16).limit("tissue").limit(""));
    EXPECT_EQ(jsonOf(cleared->parameters()), jsonOf(p));
}

TEST(ExpandCells, ValidationRefusals) {
    const auto refusal = [](const ExpandCellsParameters& parameters) {
        return failureOf([&parameters] { makeExpandCells(parameters); });
    };
    EXPECT_EQ(refusal(ExpandCellsParameters().radiusPx(4).maximumNucleusSizePx(16)),
              "segment.expand_cells: parameter 'nuclei' must not be empty");
    EXPECT_EQ(refusal(cellParameters(0, 16)), "segment.expand_cells: parameter 'radiusPx' must be from 1 to 4096");
    EXPECT_EQ(refusal(cellParameters(4097, 16)),
              "segment.expand_cells: parameter 'radiusPx' must be from 1 to 4096");
    EXPECT_EQ(refusal(cellParameters(4, 0)),
              "segment.expand_cells: parameter 'maximumNucleusSizePx' must be from 1 to 4096");
    EXPECT_EQ(refusal(cellParameters(4, 4097)),
              "segment.expand_cells: parameter 'maximumNucleusSizePx' must be from 1 to 4096");
    EXPECT_EQ(refusal(cellParameters(4, 16).limit("nuclei")),
              "segment.expand_cells: parameter 'limit' must differ from 'nuclei'");
    // The required sizes have no default.
    EXPECT_EQ(refusal(ExpandCellsParameters().nuclei("nuclei").maximumNucleusSizePx(16)),
              "segment.expand_cells: parameter 'radiusPx' must be from 1 to 4096");

    // By name: the same refusals, and an unknown key.
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters required =
        OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(required).setInt("radiusPx", 1LL << 40)); }),
              "segment.expand_cells: parameter 'radiusPx' must be from 1 to 4096");
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(required).setString("limit", "nuclei")); }),
              "segment.expand_cells: parameter 'limit' must differ from 'nuclei'");
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(required).setInt("radius", 4)); }),
              "segment.expand_cells: unknown parameter 'radius'");
    // A required size that is absent is reported as such, not as out of range.
    EXPECT_EQ(failureOf([&] {
                  catalog.create(kName, OperationParameters().setString("nuclei", "nuclei").setInt("maximumNucleusSizePx", 16));
              }),
              "segment.expand_cells: parameter 'radiusPx' is required");
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4)); }),
              "segment.expand_cells: parameter 'maximumNucleusSizePx' is required");
}

TEST(ExpandCells, GrowthRoundTripsByNameAndTyped) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters required =
        OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);

    const OperationPtr typed =
        makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation).intensityWeight(0.5));
    EXPECT_STREQ(typed->parameters().getString("growth", nullptr), "Propagation");
    double weight = 0.0;
    EXPECT_TRUE(typed->parameters().getDouble("intensityWeight", weight));
    EXPECT_EQ(weight, 0.5);
    EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters(required)
                                               .setString("growth", "Propagation")
                                               .setDouble("intensityWeight", 0.5))
                         ->parameters()),
              jsonOf(typed->parameters()));
    EXPECT_EQ(jsonOf(catalog.create(kName, typed->parameters())->parameters()), jsonOf(typed->parameters()));
    // The mode changes neither the halo nor the declared working set.
    const OperationPtr plain = makeExpandCells(cellParameters(4, 16));
    EXPECT_EQ(typed->halo().left, plain->halo().left);
    EXPECT_EQ(typed->workingSetBytesPerLevelPixel(), plain->workingSetBytesPerLevelPixel());

    // Distance, the default, leaves the bag as it was before the key existed, given or not.
    EXPECT_EQ(plain->parameters().getString("growth", nullptr), nullptr);
    EXPECT_FALSE(plain->parameters().getDouble("intensityWeight", weight));
    EXPECT_EQ(jsonOf(makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Distance))->parameters()),
              jsonOf(plain->parameters()));
    EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters(required).setString("growth", "Distance"))->parameters()),
              jsonOf(plain->parameters()));

    // The weight is recorded only when set; 0 is a weight like any other.
    const OperationPtr unweighted = makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation));
    EXPECT_STREQ(unweighted->parameters().getString("growth", nullptr), "Propagation");
    EXPECT_FALSE(unweighted->parameters().getDouble("intensityWeight", weight));
    const OperationPtr zero =
        makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation).intensityWeight(0.0));
    EXPECT_TRUE(zero->parameters().getDouble("intensityWeight", weight));
    EXPECT_EQ(weight, 0.0);

    // The getters.
    ExpandCellsParameters parameters = cellParameters(4, 16);
    EXPECT_EQ(parameters.growth(), CellGrowth::Distance);
    EXPECT_FALSE(parameters.hasIntensityWeight());
    EXPECT_EQ(parameters.intensityWeight(), 0.0);
    parameters.growth(CellGrowth::Propagation).intensityWeight(0.5);
    EXPECT_EQ(parameters.growth(), CellGrowth::Propagation);
    EXPECT_TRUE(parameters.hasIntensityWeight());
    EXPECT_EQ(parameters.intensityWeight(), 0.5);
}

TEST(ExpandCells, IntensityWeightRefusedWithDistance) {
    const std::string message =
        "segment.expand_cells: parameter 'intensityWeight' applies only to Propagation growth";
    EXPECT_THROW(makeExpandCells(cellParameters(4, 16).intensityWeight(1.0)), InvalidArgumentError);
    EXPECT_EQ(failureOf([] { makeExpandCells(cellParameters(4, 16).intensityWeight(1.0)); }), message);
    EXPECT_EQ(failureOf([] {
                  makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Distance).intensityWeight(0.0));
              }),
              message);

    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters weighted = OperationParameters()
                                             .setString("nuclei", "nuclei")
                                             .setInt("radiusPx", 4)
                                             .setInt("maximumNucleusSizePx", 16)
                                             .setDouble("intensityWeight", 1.0);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, weighted); }), message);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(weighted).setString("growth", "Distance")); }),
              message);
}

TEST(ExpandCells, IntensityWeightRejected) {
    for (const double weight : {-1.0, std::numeric_limits<double>::quiet_NaN(),
                                std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()}) {
        ExpandCellsParameters parameters = cellParameters(4, 16).growth(CellGrowth::Propagation).intensityWeight(2.0);
        EXPECT_THROW(parameters.intensityWeight(weight), InvalidArgumentError) << weight;
        EXPECT_EQ(failureOf([&] { parameters.intensityWeight(weight); }),
                  "ExpandCellsParameters: parameter 'intensityWeight' must be finite and not negative")
            << weight;
        EXPECT_EQ(parameters.intensityWeight(), 2.0) << "a refused weight changed the parameters";
    }
    EXPECT_EQ(failureOf([] {
                  OperationCatalog::instance().create(kName, OperationParameters()
                                                                 .setString("nuclei", "nuclei")
                                                                 .setInt("radiusPx", 4)
                                                                 .setInt("maximumNucleusSizePx", 16)
                                                                 .setString("growth", "Propagation")
                                                                 .setDouble("intensityWeight", -1.0));
              }),
              "segment.expand_cells: parameter 'intensityWeight' must be finite and not negative");
}

TEST(ExpandCells, IntensityCeilingRecordedOnlyWhenSet) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters propagation = OperationParameters()
                                                .setString("nuclei", "nuclei")
                                                .setInt("radiusPx", 4)
                                                .setInt("maximumNucleusSizePx", 16)
                                                .setString("growth", "Propagation");
    double ceiling = 0.0;

    const OperationPtr unset = makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation));
    EXPECT_FALSE(unset->parameters().getDouble("intensityCeiling", ceiling));
    EXPECT_FALSE(makeExpandCells(cellParameters(4, 16))->parameters().getDouble("intensityCeiling", ceiling));

    // Any finite value, 0 and negative ones among them, with a weight or without.
    for (const double value : {0.75, 0.0, -2.0}) {
        const OperationPtr typed =
            makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation).intensityCeiling(value));
        EXPECT_TRUE(typed->parameters().getDouble("intensityCeiling", ceiling)) << value;
        EXPECT_EQ(ceiling, value);
        EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters(propagation).setDouble("intensityCeiling", value))
                             ->parameters()),
                  jsonOf(typed->parameters()));
        EXPECT_EQ(jsonOf(catalog.create(kName, typed->parameters())->parameters()), jsonOf(typed->parameters()));
        // It takes no buffer and changes no path's reach.
        EXPECT_EQ(typed->halo().left, unset->halo().left);
        EXPECT_EQ(typed->workingSetBytesPerLevelPixel(), unset->workingSetBytesPerLevelPixel());
    }

    // The getters.
    ExpandCellsParameters parameters = cellParameters(4, 16);
    EXPECT_FALSE(parameters.hasIntensityCeiling());
    EXPECT_EQ(parameters.intensityCeiling(), std::numeric_limits<double>::infinity());
    parameters.intensityCeiling(0.75);
    EXPECT_TRUE(parameters.hasIntensityCeiling());
    EXPECT_EQ(parameters.intensityCeiling(), 0.75);
    EXPECT_FALSE(parameters.hasIntensityWeight());
}

TEST(ExpandCells, IntensityCeilingRefusedWithDistance) {
    const std::string message =
        "segment.expand_cells: parameter 'intensityCeiling' applies only to Propagation growth";
    EXPECT_THROW(makeExpandCells(cellParameters(4, 16).intensityCeiling(1.0)), InvalidArgumentError);
    EXPECT_EQ(failureOf([] { makeExpandCells(cellParameters(4, 16).intensityCeiling(1.0)); }), message);
    EXPECT_EQ(failureOf([] {
                  makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Distance).intensityCeiling(0.0));
              }),
              message);

    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters capped = OperationParameters()
                                           .setString("nuclei", "nuclei")
                                           .setInt("radiusPx", 4)
                                           .setInt("maximumNucleusSizePx", 16)
                                           .setDouble("intensityCeiling", 1.0);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, capped); }), message);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(capped).setString("growth", "Distance")); }),
              message);
}

TEST(ExpandCells, IntensityCeilingRejected) {
    // By name such a value cannot arrive: OperationParameters::setDouble() refuses it.
    for (const double ceiling : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity()}) {
        ExpandCellsParameters parameters = cellParameters(4, 16).growth(CellGrowth::Propagation).intensityCeiling(2.0);
        EXPECT_THROW(parameters.intensityCeiling(ceiling), InvalidArgumentError) << ceiling;
        EXPECT_EQ(failureOf([&] { parameters.intensityCeiling(ceiling); }),
                  "ExpandCellsParameters: parameter 'intensityCeiling' must be finite")
            << ceiling;
        EXPECT_EQ(parameters.intensityCeiling(), 2.0) << "a refused ceiling changed the parameters";
    }
}

TEST(ExpandCells, MembraneParametersRecordedOnlyWhenSet) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters required =
        OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);
    int64_t integer = 0;
    double real = 0.0;

    const OperationPtr unset = makeExpandCells(cellParameters(4, 16));
    for (const OperationPtr& op : {unset, catalog.create(kName, required)}) {
        EXPECT_FALSE(op->parameters().getInt("membraneWidthPx", integer));
        EXPECT_FALSE(op->parameters().getInt("membranePlane", integer));
        EXPECT_FALSE(op->parameters().getDouble("membraneThreshold", real));
    }

    for (const CellGrowth growth : {CellGrowth::Distance, CellGrowth::Propagation}) {
        const std::string label = growth == CellGrowth::Distance ? "Distance" : "Propagation";
        const OperationParameters named = OperationParameters(required).setString("growth", label.c_str());

        const OperationPtr width = makeExpandCells(cellParameters(4, 16).growth(growth).membraneWidthPx(3));
        EXPECT_TRUE(width->parameters().getInt("membraneWidthPx", integer)) << label;
        EXPECT_EQ(integer, 3) << label;
        EXPECT_FALSE(width->parameters().getInt("membranePlane", integer)) << label;
        EXPECT_FALSE(width->parameters().getDouble("membraneThreshold", real)) << label;
        EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters(named).setInt("membraneWidthPx", 3))->parameters()),
                  jsonOf(width->parameters()))
            << label;

        const OperationPtr all = makeExpandCells(
            cellParameters(4, 16).growth(growth).membraneWidthPx(3).membranePlane(1).membraneThreshold(0.5));
        EXPECT_TRUE(all->parameters().getInt("membraneWidthPx", integer)) << label;
        EXPECT_EQ(integer, 3) << label;
        EXPECT_TRUE(all->parameters().getInt("membranePlane", integer)) << label;
        EXPECT_EQ(integer, 1) << label;
        EXPECT_TRUE(all->parameters().getDouble("membraneThreshold", real)) << label;
        EXPECT_EQ(real, 0.5) << label;
        EXPECT_EQ(jsonOf(catalog.create(kName, OperationParameters(named)
                                                   .setInt("membraneWidthPx", 3)
                                                   .setInt("membranePlane", 1)
                                                   .setDouble("membraneThreshold", 0.5))
                             ->parameters()),
                  jsonOf(all->parameters()))
            << label;

        for (const OperationPtr& op : {width, all}) {
            const OperationPtr again = catalog.create(kName, op->parameters());
            EXPECT_EQ(jsonOf(again->parameters()), jsonOf(op->parameters())) << label;
            // The band test needs no more halo: a pixel carries a cell's label only
            // within the radius of the cell's own nucleus.
            for (const OperationPtr& same : {op, again}) {
                EXPECT_EQ(same->halo().left, unset->halo().left) << label;
                EXPECT_EQ(same->halo().top, unset->halo().top) << label;
                EXPECT_EQ(same->halo().right, unset->halo().right) << label;
                EXPECT_EQ(same->halo().bottom, unset->halo().bottom) << label;
                EXPECT_EQ(same->workingSetBytesPerLevelPixel(), unset->workingSetBytesPerLevelPixel()) << label;
            }
        }
    }

    // Plane 0 given is recorded, like any other plane; so are the ends of the ranges.
    const OperationPtr first = makeExpandCells(cellParameters(4, 16).membraneWidthPx(1).membranePlane(0));
    EXPECT_TRUE(first->parameters().getInt("membranePlane", integer));
    EXPECT_EQ(integer, 0);
    const OperationPtr last = makeExpandCells(cellParameters(4, 16).membraneWidthPx(32).membranePlane(2));
    EXPECT_TRUE(last->parameters().getInt("membraneWidthPx", integer));
    EXPECT_EQ(integer, 32);
    EXPECT_TRUE(last->parameters().getInt("membranePlane", integer));
    EXPECT_EQ(integer, 2);

    // The getters.
    ExpandCellsParameters parameters = cellParameters(4, 16);
    EXPECT_FALSE(parameters.hasMembraneWidthPx());
    EXPECT_EQ(parameters.membraneWidthPx(), 0);
    EXPECT_EQ(parameters.membranePlane(), 0);
    EXPECT_FALSE(parameters.hasMembraneThreshold());
    EXPECT_TRUE(std::isnan(parameters.membraneThreshold()));
    parameters.membraneWidthPx(3).membranePlane(1).membraneThreshold(-0.5);
    EXPECT_TRUE(parameters.hasMembraneWidthPx());
    EXPECT_EQ(parameters.membraneWidthPx(), 3);
    EXPECT_EQ(parameters.membranePlane(), 1);
    EXPECT_TRUE(parameters.hasMembraneThreshold());
    EXPECT_EQ(parameters.membraneThreshold(), -0.5);
}

TEST(ExpandCells, MembraneParametersRejected) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters required =
        OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);
    const OperationParameters banded = OperationParameters(required).setInt("membraneWidthPx", 3);
    const std::string badWidth = "parameter 'membraneWidthPx' must be from 1 to 32";
    const std::string badPlane = "parameter 'membranePlane' must be from 0 to 2";
    const std::string operation = "segment.expand_cells: ";
    const std::string typed = "ExpandCellsParameters: ";

    // Typed: the setter refuses and changes nothing.
    ExpandCellsParameters parameters =
        cellParameters(4, 16).membraneWidthPx(3).membranePlane(1).membraneThreshold(0.5);
    for (const int32_t width : {0, 33, -1}) {
        EXPECT_THROW(parameters.membraneWidthPx(width), InvalidArgumentError) << width;
        EXPECT_EQ(failureOf([&] { parameters.membraneWidthPx(width); }), typed + badWidth) << width;
    }
    for (const int32_t plane : {-1, 3}) {
        EXPECT_THROW(parameters.membranePlane(plane), InvalidArgumentError) << plane;
        EXPECT_EQ(failureOf([&] { parameters.membranePlane(plane); }), typed + badPlane) << plane;
    }
    for (const double threshold : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                                   -std::numeric_limits<double>::infinity()}) {
        EXPECT_THROW(parameters.membraneThreshold(threshold), InvalidArgumentError) << threshold;
        EXPECT_EQ(failureOf([&] { parameters.membraneThreshold(threshold); }),
                  typed + "parameter 'membraneThreshold' must be finite")
            << threshold;
        // By name such a value cannot arrive: the bag refuses it.
        EXPECT_THROW(OperationParameters(banded).setDouble("membraneThreshold", threshold), InvalidArgumentError)
            << threshold;
    }
    EXPECT_EQ(parameters.membraneWidthPx(), 3) << "a refused width changed the parameters";
    EXPECT_EQ(parameters.membranePlane(), 1) << "a refused plane changed the parameters";
    EXPECT_EQ(parameters.membraneThreshold(), 0.5) << "a refused threshold changed the parameters";

    // By name; the values beyond int32 would be in range if they were narrowed first.
    for (const int64_t width : {int64_t{0}, int64_t{33}, int64_t{-1}, (int64_t{1} << 32) + 3}) {
        EXPECT_EQ(failureOf([&] {
                      catalog.create(kName, OperationParameters(required).setInt("membraneWidthPx", width));
                  }),
                  operation + badWidth)
            << width;
    }
    for (const int64_t plane : {int64_t{-1}, int64_t{3}, int64_t{1} << 32}) {
        EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(banded).setInt("membranePlane", plane)); }),
                  operation + badPlane)
            << plane;
    }

    // A plane or a threshold says nothing without a width.
    const std::string planeAlone = operation + "parameter 'membranePlane' applies only with membraneWidthPx";
    const std::string thresholdAlone = operation + "parameter 'membraneThreshold' applies only with membraneWidthPx";
    EXPECT_THROW(makeExpandCells(cellParameters(4, 16).membranePlane(0)), InvalidArgumentError);
    EXPECT_EQ(failureOf([] { makeExpandCells(cellParameters(4, 16).membranePlane(0)); }), planeAlone);
    EXPECT_EQ(failureOf([] { makeExpandCells(cellParameters(4, 16).membraneThreshold(0.5)); }), thresholdAlone);
    EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(required).setInt("membranePlane", 0)); }),
              planeAlone);
    EXPECT_EQ(
        failureOf([&] { catalog.create(kName, OperationParameters(required).setDouble("membraneThreshold", 0.5)); }),
        thresholdAlone);

    // The wrong type, by name.
    const std::pair<const char*, OperationParameters> mistyped[] = {
        {"membraneWidthPx", OperationParameters(required).setString("membraneWidthPx", "3")},
        {"membranePlane", OperationParameters(banded).setDouble("membranePlane", 0.5)},
        {"membraneThreshold", OperationParameters(banded).setString("membraneThreshold", "0.5")}};
    for (const auto& bag : mistyped) {
        EXPECT_THROW(catalog.create(kName, bag.second), InvalidArgumentError) << bag.first;
        const std::string message = failureOf([&] { catalog.create(kName, bag.second); });
        EXPECT_TRUE(contains(message, operation + "parameter '" + bag.first + "'")) << message;
    }
}

TEST(ExpandCells, MembranePlaneBeyondTheInputIsRefused) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const std::string refusal =
        failureOf([&] { run(layout, cellParameters(4, 16).membraneWidthPx(2).membranePlane(1), {{"nuclei", &raw}}, 16); });
    EXPECT_TRUE(contains(refusal, "segment.expand_cells: membranePlane 1 but the input has 1 planes")) << refusal;
    // Plane 0, given or not, is there.
    EXPECT_EQ(run(layout, cellParameters(4, 16).membraneWidthPx(2).membranePlane(0), {{"nuclei", &raw}}, 16)
                  .objects.size(),
              1u);
    EXPECT_EQ(run(layout, cellParameters(4, 16).membraneWidthPx(2), {{"nuclei", &raw}}, 16).objects.size(), 1u);

    const OperationPtr third = makeExpandCells(cellParameters(4, 16).membraneWidthPx(2).membranePlane(2));
    EXPECT_EQ(failureOf([&] { third->outputPlaneCount(2); }),
              "segment.expand_cells: membranePlane 2 but the input has 2 planes");
    EXPECT_EQ(third->outputPlaneCount(3), 1);
    // The count itself is judged first.
    EXPECT_TRUE(contains(failureOf([&] { third->outputPlaneCount(0); }), "one to three planes"));
}

TEST(ExpandCells, GrowthSpellingRefused) {
    const std::string message = "segment.expand_cells: parameter 'growth' must be Distance or Propagation";
    const OperationCatalog& catalog = OperationCatalog::instance();
    const OperationParameters required =
        OperationParameters().setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16);
    for (const char* spelling : {"Geodesic", "propagation", ""}) {
        EXPECT_EQ(failureOf([&] { catalog.create(kName, OperationParameters(required).setString("growth", spelling)); }),
                  message)
            << "'" << spelling << "'";
    }
    // Typed: a value that is no enumerator.
    EXPECT_EQ(failureOf([] { makeExpandCells(cellParameters(4, 16).growth(static_cast<CellGrowth>(2))); }), message);
}

TEST(ExpandCells, TwoDistantDiscsGrowByTheRadius) {
    const Layout layout(160, 100, {disc(40, 50, 10), disc(120, 50, 10)});
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 10, 40, kNothingBlocked);
    // Each cell: every pixel within 10 of a pixel of its disc, the disc's own
    // included, counted directly.
    for (int32_t s = 0; s < 2; ++s) {
        int64_t within = 0;
        int64_t cell = 0;
        for (int64_t y = 0; y < layout.height(); ++y) {
            for (int64_t x = 0; x < layout.width(); ++x) {
                bool near = false;
                for (int64_t sy = y - 10; sy <= y + 10 && !near; ++sy) {
                    for (int64_t sx = x - 10; sx <= x + 10 && !near; ++sx) {
                        near = layout.shapeAt(sx, sy) == s && (sx - x) * (sx - x) + (sy - y) * (sy - y) <= 100;
                    }
                }
                within += near ? 1 : 0;
                cell += reference[static_cast<size_t>(y * layout.width() + x)] == s ? 1 : 0;
            }
        }
        ASSERT_EQ(cell, within) << "the reference itself, shape " << s;
    }
    for (const int32_t tileSize : kTileSizes) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = run(layout, cellParameters(10, 40), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 2u) << label;
        expectCells(layout, reference, cells, label);
        std::vector<int64_t> tags = cells.provenance;
        std::sort(tags.begin(), tags.end());
        EXPECT_EQ(tags, (std::vector<int64_t>{layout.anchor(0), layout.anchor(1)})) << label;
        EXPECT_EQ(cells.counts.oversize, 0) << label;
    }
}

TEST(ExpandCells, BisectorBetweenTwoDiscs) {
    // Three free columns between the discs; the middle one ties.
    const Layout layout(160, 100, {disc(60, 50, 10), disc(84, 50, 10)});
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 10, 40, kNothingBlocked);
    // The tied column goes to the left disc, whose nucleus pixel has the smaller column.
    EXPECT_EQ(reference[static_cast<size_t>(50 * layout.width() + 72)], 0);
    EXPECT_EQ(reference[static_cast<size_t>(50 * layout.width() + 73)], 1);
    for (const int32_t tileSize : kTileSizes) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = run(layout, cellParameters(10, 40), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 2u) << label;
        expectCells(layout, reference, cells, label);
        const std::set<int64_t> left = pixelsOf(cells.objects[0], layout.width());
        for (const int64_t pixel : pixelsOf(cells.objects[1], layout.width())) {
            EXPECT_EQ(left.count(pixel), 0u) << label << ": pixel " << pixel << " in both cells";
        }
    }
}

TEST(ExpandCells, LimitRasterStopsGrowthAndKeepsTheNucleusPiece) {
    // The disc spans columns 50 to 70, its cell up to 80. The limit is 0 on
    // columns 74 to 76, which cuts columns 77 to 80 off the cell, and on
    // columns 58 to 60, through the nucleus, whose pixels stay its own.
    const Layout layout(160, 100, {disc(60, 50, 10)});
    ts::AnchorSource raw = layout.raw();
    const auto blocked = [](int64_t x, int64_t) { return (x >= 74 && x <= 76) || (x >= 58 && x <= 60); };
    ts::AnchorSource limit([blocked](int64_t x, int64_t y) -> int64_t { return blocked(x, y) ? 0 : 1; },
                           DataType::UInt16);
    const std::vector<int32_t> reference = referenceCells(layout, 10, 40, blocked);
    for (const int32_t tileSize : kTileSizes) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells =
            run(layout, cellParameters(10, 40).limit("tissue"), {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        expectCells(layout, reference, cells, label);
        const std::set<int64_t> pixels = pixelsOf(cells.objects[0], layout.width());
        for (const int64_t pixel : pixels) {
            const int64_t x = pixel % layout.width();
            const int64_t y = pixel / layout.width();
            EXPECT_TRUE(x < 74) << label << ": pixel (" << x << ", " << y << ") in or beyond the gap";
            if (x >= 58 && x <= 60) {
                EXPECT_EQ(layout.shapeAt(x, y), 0) << label << ": a blocked pixel outside the nucleus";
            }
        }
        for (int64_t y = 0; y < layout.height(); ++y) {
            for (int64_t x = 0; x < layout.width(); ++x) {
                if (layout.shapeAt(x, y) == 0) {
                    EXPECT_EQ(pixels.count(y * layout.width() + x), 1u)
                        << label << ": nucleus pixel (" << x << ", " << y << ") not in its cell";
                }
            }
        }
    }
}

TEST(ExpandCells, OversizeNucleusGetsNoCellAndBlocksNeighbours) {
    // An 80 x 6 bar four rows below a disc: wider than 40, so it grows no cell,
    // and the disc's cell, which would reach row 75, stops at its top.
    const Layout layout(160, 100, {disc(60, 55, 10), rect(20, 70, 80, 6)});
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 10, 40, kNothingBlocked);
    for (const int32_t tileSize : kTileSizes) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = run(layout, cellParameters(10, 40), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        EXPECT_EQ(cells.provenance[0], layout.anchor(0)) << label;
        EXPECT_EQ(cells.counts.oversize, 1) << label;
        expectCells(layout, reference, cells, label);
        for (const int64_t pixel : pixelsOf(cells.objects[0], layout.width())) {
            EXPECT_NE(layout.shapeAt(pixel % layout.width(), pixel / layout.width()), 1)
                << label << ": a bar pixel in the disc's cell";
        }
    }
}

TEST(ExpandCells, OversizeCompetitorCutByTheHaloIsJudgedTheSame) {
    // A 10 x 4 nucleus anchored at column 31, whose cell reaches column 42, and
    // an oversize 100 x 4 bar from column 43, which would win column 42 as a
    // seed. A halo of size + 2 * radius shows the first tile only three of the
    // bar's columns, so it would grow the bar there and nowhere else; with
    // 2 * size + 2 * radius every tile sees a side longer than the size.
    const Layout layout(200, 40, {rect(31, 10, 10, 4), rect(43, 10, 100, 4)});
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 2, 10, kNothingBlocked);
    EXPECT_EQ(reference[static_cast<size_t>(10 * layout.width() + 42)], 0)
        << "the bar blocks, so column 42 is the nucleus's";
    for (const int32_t tileSize : {256, 32, 16, 8}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = run(layout, cellParameters(2, 10), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        EXPECT_EQ(cells.counts.oversize, 1) << label;
        expectCells(layout, reference, cells, label);
    }
}

TEST(ExpandCells, NaNInTheLimitBlocksLikeZero) {
    // As LimitRasterStopsGrowthAndKeepsTheNucleusPiece, the limit a Float32
    // raster holding NaN where the other holds 0.
    const Layout layout(160, 100, {disc(60, 50, 10)});
    ts::AnchorSource raw = layout.raw();
    const auto blocked = [](int64_t x, int64_t) { return (x >= 74 && x <= 76) || (x >= 58 && x <= 60); };
    FloatSource nanLimit([blocked](int64_t x, int64_t y) {
        return blocked(x, y) ? std::numeric_limits<float>::quiet_NaN() : 0.5f;
    });
    ts::AnchorSource zeroLimit([blocked](int64_t x, int64_t y) -> int64_t { return blocked(x, y) ? 0 : 1; },
                               DataType::UInt16);
    const std::vector<int32_t> reference = referenceCells(layout, 10, 40, blocked);
    for (const int32_t tileSize : kTileSizes) {
        const std::string label = "tile " + std::to_string(tileSize);
        const ExpandCellsParameters parameters = cellParameters(10, 40).limit("tissue");
        const Cells withNaN = run(layout, parameters, {{"nuclei", &raw}, {"tissue", &nanLimit}}, tileSize);
        ASSERT_EQ(withNaN.objects.size(), 1u) << label;
        expectCells(layout, reference, withNaN, label);
        const Cells withZero = run(layout, parameters, {{"nuclei", &raw}, {"tissue", &zeroLimit}}, tileSize);
        ts::expectSameObjects(withZero.objects, withNaN.objects, label + ": NaN against 0");
    }
}

TEST(ExpandCells, RadiusOneGrowsOnePixelRing) {
    // Two discs one free column apart, which ties and goes to the left disc, and
    // a rectangle alone; radius 1 and size 10, so a halo of 22 and 16-px tiles
    // smaller than it.
    const Layout layout(96, 64, {disc(20, 30, 3), disc(28, 30, 3), rect(50, 20, 6, 4)});
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 1, 10, kNothingBlocked);
    EXPECT_EQ(reference[static_cast<size_t>(30 * layout.width() + 24)], 0) << "the tied column";
    // The rectangle's cell: its pixels and the four sides one pixel out, not the corners.
    EXPECT_EQ(std::count(reference.begin(), reference.end(), 2), 6 * 4 + 2 * 6 + 2 * 4);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = run(layout, cellParameters(1, 10), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 3u) << label;
        expectCells(layout, reference, cells, label);
    }
}

namespace {

MeasurementUnit unitOf(const ObjectRecord& record, const char* name) {
    Measurement m;
    EXPECT_TRUE(record.measurements().find(name, m)) << name;
    return m.unit();
}

bool has(const ObjectRecord& record, const std::string& name) {
    Measurement m;
    return record.measurements().find(name.c_str(), m);
}

std::string planeMean(const char* compartment, int32_t plane) {
    return std::string(compartment) + ".plane." + std::to_string(plane) + ".mean";
}

} // namespace

TEST(ExpandCells, CompartmentMeasurementsMatchHandSums) {
    // One disc of radius 6 grown by 4, on a two-plane input: plane 0 holds the
    // column, plane 1 the row, both integers.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const auto scene = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32, slideio::DataType::DT_Float32},
        [](int channel, int64_t x, int64_t y) { return static_cast<double>(channel == 0 ? x : y); });
    int64_t discPixels = 0;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            discPixels += layout.shapeAt(x, y) == 0 ? 1 : 0;
        }
    }
    // The hand sums over the reference cell's pixels in row-major order: [0]
    // the nucleus, [1] the cytoplasm; per plane.
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    int64_t counts[2] = {0, 0};
    double sums[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (reference[static_cast<size_t>(y * layout.width() + x)] != 0) {
                continue;
            }
            const int c = layout.shapeAt(x, y) == 0 ? 0 : 1;
            ++counts[c];
            sums[c][0] += static_cast<double>(x);
            sums[c][1] += static_cast<double>(y);
        }
    }
    ASSERT_EQ(counts[0], discPixels);
    ASSERT_GT(counts[1], 0);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(4, 20)));
        const std::vector<ObjectRecord> objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
        ASSERT_EQ(objects.size(), 1u) << label;
        const ObjectRecord& cell = objects[0];
        EXPECT_EQ(measurement(cell, "area"), static_cast<double>(counts[0] + counts[1])) << label;
        EXPECT_EQ(measurement(cell, "nucleus.area"), static_cast<double>(counts[0])) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), static_cast<double>(counts[1])) << label;
        EXPECT_EQ(measurement(cell, "nucleus.fraction"),
                  static_cast<double>(counts[0]) / (static_cast<double>(counts[0]) + static_cast<double>(counts[1])))
            << label;
        EXPECT_EQ(unitOf(cell, "nucleus.area"), MeasurementUnit::SquarePixels) << label;
        EXPECT_EQ(unitOf(cell, "cytoplasm.area"), MeasurementUnit::SquarePixels) << label;
        EXPECT_EQ(unitOf(cell, "nucleus.fraction"), MeasurementUnit::Dimensionless) << label;
        for (int32_t p = 0; p < 2; ++p) {
            const double nucleus = sums[0][p] / static_cast<double>(counts[0]);
            const double cytoplasm = sums[1][p] / static_cast<double>(counts[1]);
            const double whole = (sums[0][p] + sums[1][p]) / static_cast<double>(counts[0] + counts[1]);
            EXPECT_NEAR(measurement(cell, planeMean("nucleus", p).c_str()), nucleus, 1e-9) << label << ", " << p;
            EXPECT_NEAR(measurement(cell, planeMean("cytoplasm", p).c_str()), cytoplasm, 1e-9) << label << ", " << p;
            EXPECT_NEAR(measurement(cell, planeMean("cell", p).c_str()), whole, 1e-9) << label << ", " << p;
            EXPECT_EQ(unitOf(cell, planeMean("cell", p).c_str()), MeasurementUnit::Intensity) << label;
        }
        EXPECT_FALSE(has(cell, planeMean("cell", 2))) << label << ": a plane the input does not have";
    }
}

TEST(ExpandCells, NucleusOutsideTheLimitKeepsItsPixels) {
    // The limit is 0 everywhere: the cell is the nucleus, with no cytoplasm.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource limit([](int64_t, int64_t) -> int64_t { return 0; }, DataType::UInt16);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells =
            run(layout, cellParameters(4, 20).limit("tissue"), {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const ObjectRecord& cell = cells.objects[0];
        EXPECT_EQ(measurement(cell, "nucleus.area"), measurement(cell, "area")) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), 0.0) << label;
        EXPECT_EQ(measurement(cell, "nucleus.fraction"), 1.0) << label;
        EXPECT_FALSE(has(cell, planeMean("cytoplasm", 0))) << label;
        EXPECT_TRUE(has(cell, planeMean("nucleus", 0))) << label;
        EXPECT_EQ(measurement(cell, planeMean("cell", 0).c_str()), measurement(cell, planeMean("nucleus", 0).c_str()))
            << label;
    }
}

TEST(ExpandCells, MeasurementsAreInLevel0Units) {
    // Run at level 1 of a two-level scene, 2 level-0 pixels per level-1 pixel:
    // the layout is at level 1, each nucleus anchored at the level-0 corner of
    // its first level-1 pixel.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    const int64_t anchor = layout.anchor(0);
    const int64_t anchor0 = ts::packedPixel(2 * (anchor & ((int64_t(1) << 31) - 1)), 2 * (anchor >> 31));
    ts::AnchorSource raw([layout, anchor0](int64_t x, int64_t y) -> int64_t {
        return layout.shapeAt(x, y) == 0 ? anchor0 : -1;
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene(
        {{2 * layout.width(), 2 * layout.height(), 0, 0}, {layout.width(), layout.height(), 0, 0}},
        {slideio::DataType::DT_Float32}, [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    const int64_t cellPixels = std::count(reference.begin(), reference.end(), 0);
    int64_t discPixels = 0;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            discPixels += layout.shapeAt(x, y) == 0 ? 1 : 0;
        }
    }
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(4, 20)));
        spec.analysisLevel(1);
        std::vector<int64_t> provenance;
        const std::vector<ObjectRecord> objects =
            ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &provenance);
        ASSERT_EQ(objects.size(), 1u) << label;
        EXPECT_EQ(provenance, std::vector<int64_t>{anchor0}) << label;
        const ObjectRecord& cell = objects[0];
        EXPECT_EQ(measurement(cell, "area"), 4.0 * static_cast<double>(cellPixels)) << label;
        EXPECT_EQ(measurement(cell, "nucleus.area"), 4.0 * static_cast<double>(discPixels)) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), 4.0 * static_cast<double>(cellPixels - discPixels)) << label;
        EXPECT_EQ(measurement(cell, "nucleus.fraction"),
                  4.0 * static_cast<double>(discPixels) /
                      (4.0 * static_cast<double>(discPixels) + 4.0 * static_cast<double>(cellPixels - discPixels)))
            << label;
    }
}

TEST(ExpandCells, NaNSamplesAreSkippedPerCompartment) {
    // One plane: NaN on every nucleus pixel and on the cytoplasm's even
    // columns, the column elsewhere. The nucleus has no mean; the cytoplasm's
    // and the cell's are over the odd cytoplasm columns.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32},
        [copy](int, int64_t x, int64_t y) {
            return copy.shapeAt(x, y) == 0 || x % 2 == 0 ? std::numeric_limits<double>::quiet_NaN()
                                                         : static_cast<double>(x);
        });
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    int64_t nucleusPixels = 0;
    int64_t cytoplasmPixels = 0;
    int64_t samples = 0;
    double sum = 0.0;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (reference[static_cast<size_t>(y * layout.width() + x)] != 0) {
                continue;
            }
            if (layout.shapeAt(x, y) == 0) {
                ++nucleusPixels;
                continue;
            }
            ++cytoplasmPixels;
            if (x % 2 != 0) {
                ++samples;
                sum += static_cast<double>(x);
            }
        }
    }
    ASSERT_GT(samples, 0);
    ASSERT_LT(samples, cytoplasmPixels);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(4, 20)));
        const std::vector<ObjectRecord> objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
        ASSERT_EQ(objects.size(), 1u) << label;
        const ObjectRecord& cell = objects[0];
        // NaN samples leave the areas as they are.
        EXPECT_EQ(measurement(cell, "nucleus.area"), static_cast<double>(nucleusPixels)) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), static_cast<double>(cytoplasmPixels)) << label;
        EXPECT_FALSE(has(cell, planeMean("nucleus", 0))) << label;
        const double mean = sum / static_cast<double>(samples);
        EXPECT_NEAR(measurement(cell, planeMean("cytoplasm", 0).c_str()), mean, 1e-9) << label;
        EXPECT_NEAR(measurement(cell, planeMean("cell", 0).c_str()), mean, 1e-9) << label;
    }

    // The same cell with a membrane of 2 pixels, all of them NaN: it has an
    // area and no mean, and the cytoplasm inside it keeps its own.
    const std::set<int64_t> band = referenceBand(reference, layout, 0, 2);
    ASSERT_FALSE(band.empty());
    ASSERT_LT(static_cast<int64_t>(band.size()), cytoplasmPixels);
    const auto nanBand = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32},
        [copy, band](int, int64_t x, int64_t y) {
            return band.count(y * copy.width() + x) != 0 ? std::numeric_limits<double>::quiet_NaN() : 7.0;
        });
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "membrane, tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(4, 20).membraneWidthPx(2)));
        const std::vector<ObjectRecord> objects = ts::runWithRasters(nanBand, spec, tileSize, {{"nuclei", &raw}});
        ASSERT_EQ(objects.size(), 1u) << label;
        const ObjectRecord& cell = objects[0];
        EXPECT_EQ(measurement(cell, "membrane.area"), static_cast<double>(band.size())) << label;
        EXPECT_FALSE(has(cell, planeMean("membrane", 0))) << label;
        EXPECT_EQ(measurement(cell, planeMean("cytoplasm", 0).c_str()), 7.0) << label;
        EXPECT_EQ(measurement(cell, planeMean("cell", 0).c_str()), 7.0) << label;
    }
}

namespace {

// The seam scene of test_refine_objects.cpp: a 700 x 700 level whose nuclei
// cross the seams of 64-, 100- and 257-pixel tiles. At radius 12 and size 40,
// its two-disc clumps (43 px across) and its 90 x 6 bar are oversize; its
// neck object (35 px), blobs and singles grow cells, as do a 40 x 40 square,
// whose cell is 64 px across, the widest a cell can be at that size and
// radius, and four discs on the column seams the clumps alone crossed.
constexpr int64_t kSeamSide = 700;
constexpr int32_t kWholeLevel = 1024;
constexpr int32_t kSeamTileSizes[] = {64, 100, 257};

Shape across(int64_t cx, int64_t cy) {
    Shape shape;
    shape.discs = {{cx, cy, 12}, {cx + 18, cy, 12}};
    return shape;
}

Shape down(int64_t cx, int64_t cy) {
    Shape shape;
    shape.discs = {{cx, cy, 12}, {cx, cy + 18, 12}};
    return shape;
}

Layout seamLayout() {
    std::vector<Shape> shapes = {across(56, 60),   across(98, 126),  across(180, 194), across(240, 256),
                                 across(295, 310), across(375, 390), across(440, 448), across(495, 507),
                                 across(570, 640), down(640, 580),   across(150, 95)};
    Shape knobbed = across(330, 160);
    knobbed.rects = {{361, 159, 3, 3}};
    shapes.push_back(knobbed);
    Shape neck;
    neck.discs = {{120, 250, 12}, {130, 250, 12}};
    shapes.push_back(neck);
    const std::pair<int64_t, int64_t> blobs[] = {{200, 64}, {400, 128}, {514, 300}, {257, 448}};
    for (const auto& centre : blobs) {
        shapes.push_back(disc(centre.first, centre.second, 9));
    }
    shapes.push_back(disc(600, 400, 10));
    shapes.push_back(rect(20, 20, 90, 6));
    const std::pair<int64_t, int64_t> singles[] = {
        {30, 150},  {30, 300},  {30, 450},  {30, 600},  {30, 680},  {170, 350}, {170, 500},
        {170, 650}, {330, 40},  {330, 500}, {330, 640}, {460, 40},  {460, 250}, {460, 560},
        {600, 40},  {600, 200}, {680, 120}, {680, 300}, {680, 470}, {250, 560}};
    for (const auto& centre : singles) {
        shapes.push_back(disc(centre.first, centre.second, 10));
    }
    shapes.push_back(rect(190, 600, 40, 40));
    // Discs on the column seams only oversize clumps cross: 64, 300, 576, 640.
    const std::pair<int64_t, int64_t> onSeams[] = {{64, 230}, {300, 580}, {576, 300}, {640, 30}};
    for (const auto& centre : onSeams) {
        shapes.push_back(disc(centre.first, centre.second, 10));
    }
    return Layout(kSeamSide, kSeamSide, std::move(shapes));
}

// Whether a box from @p from, @p extent long, has pixels on both sides of the
// seam before column or row @p seam.
bool crosses(int64_t from, int64_t extent, int64_t seam) { return from < seam && from + extent > seam; }

} // namespace

TEST(ExpandCells, TilingInvariantAtThreeSizes) {
    const Layout layout = seamLayout();
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    // A non-integer plane, so that the measurements compared bit for bit
    // across tile sizes also guard the order of the sums.
    const auto scene = ts::makeSyntheticScene(
        {{kSeamSide, kSeamSide, 0, 0}}, {slideio::DataType::DT_Float32},
        [](int, int64_t x, int64_t y) { return static_cast<double>(static_cast<float>(x * 0.37 + y * 0.11)); });
    const auto runAt = [&](int32_t tileSize) {
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(12, 40)));
        Cells result;
        result.objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &result.provenance,
                                            nullptr, &result.counts);
        return result;
    };
    int64_t grown = 0;
    int64_t oversize = 0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const Rect64 box = layout.box(s);
        if (box.width <= 40 && box.height <= 40) {
            ++grown;
        } else {
            ++oversize;
        }
    }
    ASSERT_EQ(oversize, 13);

    const Cells reference = runAt(kWholeLevel);
    ASSERT_EQ(static_cast<int64_t>(reference.objects.size()), grown);
    EXPECT_EQ(reference.counts.oversize, oversize);
    // Every cell is tagged with its own nucleus, once.
    std::vector<int64_t> tags = reference.provenance;
    std::sort(tags.begin(), tags.end());
    EXPECT_TRUE(std::adjacent_find(tags.begin(), tags.end()) == tags.end());
    // The widest cell is 64 px across, and every seam of every tile size,
    // column and row, is crossed by a cell.
    int64_t widest = 0;
    for (const ObjectRecord& cell : reference.objects) {
        widest = std::max(widest, cell.geometry().boundingBox().width);
    }
    EXPECT_EQ(widest, 64);
    for (const int32_t tile : kSeamTileSizes) {
        for (int64_t seam = tile; seam < kSeamSide; seam += tile) {
            bool column = false;
            bool row = false;
            for (const ObjectRecord& cell : reference.objects) {
                const Rect64 box = cell.geometry().boundingBox();
                column = column || crosses(box.x, box.width, seam);
                row = row || crosses(box.y, box.height, seam);
            }
            EXPECT_TRUE(column) << "no cell crosses column seam " << seam << " of " << tile;
            EXPECT_TRUE(row) << "no cell crosses row seam " << seam << " of " << tile;
        }
    }

    for (const int32_t tile : kSeamTileSizes) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
        EXPECT_EQ(tiled.counts.oversize, reference.counts.oversize) << label;
    }
}

TEST(ExpandCells, NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize) {
    // Run at level 1 of a 400 x 120 scene whose level 1 is 320 x 96: 1.25
    // level-0 pixels per level pixel. Each nucleus is anchored, as a segmenter
    // stores it, at the level-0 corner of its first level pixel, llround(1.25 v).
    // At a level ordinate 4k + 1 that rounds down, so dividing the anchor by
    // the scale and rounding down gives the pixel before the nucleus's first.
    // - Nucleus 0's first pixel is (257, 41), on the column seam of 257-pixel
    //   tiles; its anchor is (321, 51).
    // - Nuclei 1 and 2 touch: 1 covers columns 103-108 from row 20, 2 starts
    //   at (109, 21), anchored at (136, 26); the pixel (108, 20) before it is
    //   nucleus 1's.
    // - Nucleus 3's first pixel is (65, 65), on both seams of 65-pixel tiles.
    const Layout layout(320, 96, {rect(257, 41, 8, 8), rect(103, 20, 6, 6), rect(109, 21, 6, 6), rect(65, 65, 8, 8)});
    ASSERT_EQ(layout.anchor(0), ts::packedPixel(257, 41));
    ASSERT_EQ(layout.anchor(2), ts::packedPixel(109, 21));
    ASSERT_EQ(layout.anchor(3), ts::packedPixel(65, 65));
    const auto level0 = [](int64_t v) { return static_cast<int64_t>(std::llround(1.25 * static_cast<double>(v))); };
    std::vector<int64_t> anchors0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const int64_t anchor = layout.anchor(s);
        anchors0.push_back(ts::packedPixel(level0(anchor & ((int64_t(1) << 31) - 1)), level0(anchor >> 31)));
    }
    ASSERT_EQ(anchors0[0], ts::packedPixel(321, 51));
    ASSERT_EQ(anchors0[2], ts::packedPixel(136, 26));
    ts::AnchorSource raw([layout, anchors0](int64_t x, int64_t y) -> int64_t {
        const int32_t s = layout.shapeAt(x, y);
        return s < 0 ? -1 : anchors0[static_cast<size_t>(s)];
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene({{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    const auto runAt = [&](int32_t tileSize) {
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(6, 40)));
        spec.analysisLevel(1);
        Cells result;
        result.objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &result.provenance,
                                            nullptr, &result.counts);
        return result;
    };
    std::vector<int64_t> expected = anchors0;
    std::sort(expected.begin(), expected.end());

    const Cells reference = runAt(512);
    std::vector<int64_t> tags = reference.provenance;
    std::sort(tags.begin(), tags.end());
    EXPECT_EQ(tags, expected) << "the whole level";
    for (const int32_t tile : {257, 65}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
    }
}

TEST(ExpandCells, OversizeCountFollowsTheExactRoi) {
    // Level 1 of a 400 x 120 scene is 320 x 96: 1.25 level-0 pixels per level
    // pixel, so level row 41 spans level-0 rows 51 and 52. The oversize nucleus
    // (50 wide, the size 40) has its first pixel at (100, 41), its anchor at
    // (125, 51). A ROI from row 52 maps outward to level row 41, so the tile's
    // mask admits the anchor's pixel, but the ROI itself holds no object
    // anchored on row 51: the run would drop a cell there, and the nucleus is
    // not counted either. From row 51 it is.
    const Layout layout(320, 96, {rect(100, 41, 50, 8)});
    ASSERT_EQ(layout.anchor(0), ts::packedPixel(100, 41));
    const int64_t anchor0 = ts::packedPixel(125, 51);
    ts::AnchorSource raw([layout, anchor0](int64_t x, int64_t y) -> int64_t {
        return layout.shapeAt(x, y) < 0 ? -1 : anchor0;
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene({{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    const auto oversizeFrom = [&](int64_t roiTop) {
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(6, 40)));
        spec.analysisLevel(1);
        spec.restrictTo(Rect64{0, roiTop, 400, 120 - roiTop});
        Cells result;
        result.objects = ts::runWithRasters(scene, spec, 512, {{"nuclei", &raw}}, 4, &result.provenance, nullptr,
                                            &result.counts);
        EXPECT_TRUE(result.objects.empty()) << "ROI from row " << roiTop;
        return result.counts.oversize;
    };
    EXPECT_EQ(oversizeFrom(51), 1);
    EXPECT_EQ(oversizeFrom(52), 0);
}

TEST(ExpandCells, RestrictionAdmitsACellWhereItsNucleusIs) {
    // Disc 0's nucleus is anchored at (60, 40), its cell reaching up to row 30;
    // disc 1's at (120, 60).
    const Layout layout(160, 100, {disc(60, 50, 10), disc(120, 70, 10)});
    ts::AnchorSource raw = layout.raw();
    ASSERT_EQ(layout.anchor(0), ts::packedPixel(60, 40));
    ASSERT_EQ(layout.anchor(1), ts::packedPixel(120, 60));
    const Cells whole = run(layout, cellParameters(10, 40), {{"nuclei", &raw}}, 256);
    ASSERT_EQ(whole.objects.size(), 2u);
    ASSERT_EQ(whole.objects[0].geometry().boundingBox().y, 30);

    // The first ROI's top edge cuts through disc 0's cell above its nucleus
    // and holds both anchors; the second holds that cell's top rows, not its
    // anchor; each as a rectangle and as a polygon.
    const Rect64 rois[] = {{0, 35, 160, 65}, {0, 0, 160, 40}};
    for (const Rect64& roi : rois) {
        const bool holdsAnchors = roi.y == 35;
        const Point64 corners[] = {{roi.x, roi.y},
                                   {roi.x + roi.width, roi.y},
                                   {roi.x + roi.width, roi.y + roi.height},
                                   {roi.x, roi.y + roi.height}};
        Polygon polygon;
        polygon.addRing(corners, 4, false);
        for (const bool asPolygon : {false, true}) {
            PipelineSpec spec;
            spec.then(makeExpandCells(cellParameters(10, 40)));
            if (asPolygon) {
                spec.restrictToPolygon(polygon);
            } else {
                spec.restrictTo(roi);
            }
            for (const int32_t tile : {256, 32}) {
                const std::string label = "ROI at y = " + std::to_string(roi.y) +
                                          (asPolygon ? ", polygon" : ", rect") + ", " + std::to_string(tile) +
                                          "-pixel tiles";
                std::vector<int64_t> provenance;
                const std::vector<ObjectRecord> restricted =
                    ts::runWithRasters(layout.scene(), spec, tile, {{"nuclei", &raw}}, 4, &provenance);
                if (holdsAnchors) {
                    // Whole, the rows above the ROI included.
                    ts::expectSameObjects(whole.objects, restricted, label);
                    EXPECT_EQ(provenance, whole.provenance) << label;
                } else {
                    EXPECT_TRUE(restricted.empty()) << label << ": " << restricted.size() << " cells";
                }
            }
        }
    }
}

namespace {

// The default selection and IntensityIntegrated.
MeasurementSelection standardAndIntegrated() {
    return MeasurementSelection::standard().add(MeasurementKind::IntensityIntegrated);
}

} // namespace

TEST(ExpandCells, CompartmentIntegratedMatchesHandSums) {
    // Level 1 of a two-level scene, so the pixel area is 4. The plane holds
    // NaN on every nucleus pixel in its second channel, which so has no
    // nucleus sample.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    const int64_t anchor = layout.anchor(0);
    const int64_t anchor0 = ts::packedPixel(2 * (anchor & ((int64_t(1) << 31) - 1)), 2 * (anchor >> 31));
    ts::AnchorSource raw([layout, anchor0](int64_t x, int64_t y) -> int64_t {
        return layout.shapeAt(x, y) == 0 ? anchor0 : -1;
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene(
        {{2 * layout.width(), 2 * layout.height(), 0, 0}, {layout.width(), layout.height(), 0, 0}},
        {slideio::DataType::DT_Float32, slideio::DataType::DT_Float32},
        [copy](int channel, int64_t x, int64_t y) {
            return channel == 1 && copy.shapeAt(x, y) == 0 ? std::numeric_limits<double>::quiet_NaN()
                                                           : static_cast<double>(x + 1);
        });
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    // [0] the nucleus, [1] the cytoplasm.
    double sums[2] = {0.0, 0.0};
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (reference[static_cast<size_t>(y * layout.width() + x)] == 0) {
                sums[layout.shapeAt(x, y) == 0 ? 0 : 1] += static_cast<double>(x + 1);
            }
        }
    }
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(4, 20).measurements(standardAndIntegrated())));
        spec.analysisLevel(1);
        const std::vector<ObjectRecord> objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
        ASSERT_EQ(objects.size(), 1u) << label;
        const ObjectRecord& cell = objects[0];
        EXPECT_EQ(measurement(cell, "nucleus.plane.0.integrated"), 4.0 * sums[0]) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.plane.0.integrated"), 4.0 * sums[1]) << label;
        EXPECT_EQ(measurement(cell, "cell.plane.0.integrated"), 4.0 * (sums[0] + sums[1])) << label;
        EXPECT_EQ(unitOf(cell, "cell.plane.0.integrated"), MeasurementUnit::Intensity) << label;
        EXPECT_FALSE(has(cell, "nucleus.plane.1.integrated")) << label << ": no sample";
        EXPECT_EQ(measurement(cell, "cytoplasm.plane.1.integrated"), 4.0 * sums[1]) << label;
        EXPECT_EQ(measurement(cell, "cell.plane.1.integrated"), 4.0 * sums[1]) << label;
    }
}

TEST(ExpandCells, IntegratedIsOptIn) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const Cells cells = run(layout, cellParameters(4, 20), {{"nuclei", &raw}}, 16);
    ASSERT_EQ(cells.objects.size(), 1u);
    const MeasurementSet& set = cells.objects[0].measurements();
    for (int32_t i = 0; i < set.count(); ++i) {
        EXPECT_FALSE(contains(set.at(i).name(), ".integrated")) << set.at(i).name();
    }
}

namespace {

// The hand sums of one compartment on a scene whose plane 0 holds the column
// and plane 1 the row: exact integers, which together tell pixel sets of one
// size apart.
struct HandSums {
    int64_t pixels = 0;
    double sum[2] = {0.0, 0.0};
    double mean(int32_t plane) const { return sum[plane] / static_cast<double>(pixels); }
};

struct HandCell {
    HandSums nucleus;
    HandSums membrane;
    HandSums cytoplasm;
};

HandCell handCell(const std::vector<int32_t>& reference, const Layout& layout, int32_t shape, int32_t width) {
    const std::set<int64_t> band = referenceBand(reference, layout, shape, width);
    HandCell hand;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            const int64_t i = y * layout.width() + x;
            if (reference[static_cast<size_t>(i)] != shape) {
                continue;
            }
            HandSums& own = layout.shapeAt(x, y) == shape ? hand.nucleus
                            : band.count(i) != 0          ? hand.membrane
                                                          : hand.cytoplasm;
            ++own.pixels;
            own.sum[0] += static_cast<double>(x);
            own.sum[1] += static_cast<double>(y);
        }
    }
    return hand;
}

// The cells of @p layout on that scene.
Cells runOnColumnsAndRows(const Layout& layout, const ExpandCellsParameters& parameters, const Rasters& rasters,
                          int32_t tileSize) {
    const auto scene = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32, slideio::DataType::DT_Float32},
        [](int channel, int64_t x, int64_t y) { return static_cast<double>(channel == 0 ? x : y); });
    PipelineSpec spec;
    spec.then(makeExpandCells(parameters));
    Cells result;
    result.objects = ts::runWithRasters(scene, spec, tileSize, rasters, 4, &result.provenance);
    return result;
}

// The cell grown from shape @p shape, or null.
const ObjectRecord* cellOf(const Cells& cells, const Layout& layout, int32_t shape) {
    const auto tagged = std::find(cells.provenance.begin(), cells.provenance.end(), layout.anchor(shape));
    return tagged == cells.provenance.end() ? nullptr
                                            : &cells.objects[static_cast<size_t>(tagged - cells.provenance.begin())];
}

// Expects @p cell's membrane and cytoplasm to be @p hand's, by area and by the
// means of the column and the row.
void expectMembrane(const ObjectRecord& cell, const HandCell& hand, const std::string& label) {
    EXPECT_EQ(measurement(cell, "membrane.area"), static_cast<double>(hand.membrane.pixels)) << label;
    EXPECT_EQ(measurement(cell, "cytoplasm.area"), static_cast<double>(hand.cytoplasm.pixels)) << label;
    for (int32_t p = 0; p < 2; ++p) {
        EXPECT_EQ(measurement(cell, planeMean("membrane", p).c_str()), hand.membrane.mean(p)) << label << ", " << p;
        EXPECT_EQ(measurement(cell, planeMean("cytoplasm", p).c_str()), hand.cytoplasm.mean(p)) << label << ", " << p;
    }
}

// The disc of CompartmentMeasurementsMatchHandSums with a membrane of
// @p width: the three compartments are the hand-counted ones and make up the
// cell, whose own numbers and whose nucleus's are those of a run without one.
void expectMembraneOfOneDisc(int32_t width) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const HandCell hand = handCell(referenceCells(layout, 4, 20, kNothingBlocked), layout, 0, width);
    ASSERT_GT(hand.membrane.pixels, 0);
    ASSERT_GT(hand.cytoplasm.pixels, 0);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "width " + std::to_string(width) + ", tile " + std::to_string(tileSize);
        const Cells plain = runOnColumnsAndRows(layout, cellParameters(4, 20), {{"nuclei", &raw}}, tileSize);
        const Cells cells =
            runOnColumnsAndRows(layout, cellParameters(4, 20).membraneWidthPx(width), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(plain.objects.size(), 1u) << label;
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const ObjectRecord& cell = cells.objects[0];
        expectMembrane(cell, hand, label);
        const double nucleus = measurement(cell, "nucleus.area");
        const double membrane = measurement(cell, "membrane.area");
        const double cytoplasm = measurement(cell, "cytoplasm.area");
        EXPECT_EQ(nucleus, static_cast<double>(hand.nucleus.pixels)) << label;
        EXPECT_EQ(nucleus + cytoplasm + membrane, measurement(cell, "area")) << label;
        EXPECT_EQ(measurement(cell, "nucleus.fraction"), nucleus / (nucleus + cytoplasm + membrane)) << label;
        EXPECT_EQ(unitOf(cell, "membrane.area"), MeasurementUnit::SquarePixels) << label;
        for (int32_t p = 0; p < 2; ++p) {
            EXPECT_EQ(unitOf(cell, planeMean("membrane", p).c_str()), MeasurementUnit::Intensity) << label;
            for (const char* compartment : {"nucleus", "cell"}) {
                const std::string name = planeMean(compartment, p);
                ASSERT_TRUE(has(plain.objects[0], name)) << label << ": " << name;
                EXPECT_EQ(measurement(cell, name.c_str()), measurement(plain.objects[0], name.c_str()))
                    << label << ": " << name;
            }
        }
        EXPECT_FALSE(has(cell, planeMean("membrane", 2))) << label << ": a plane the input does not have";
    }
}

using Plane = std::function<double(int64_t, int64_t)>;

// The cells grown on one Float32 plane holding plane(x, y).
Cells runOnPlane(const Layout& layout, const Plane& plane, const ExpandCellsParameters& parameters,
                 const Rasters& rasters, int32_t tileSize) {
    const auto scene =
        ts::makeSyntheticScene({{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32},
                               [plane](int, int64_t x, int64_t y) { return plane(x, y); });
    PipelineSpec spec;
    spec.then(makeExpandCells(parameters));
    Cells result;
    result.objects =
        ts::runWithRasters(scene, spec, tileSize, rasters, 4, &result.provenance, nullptr, &result.counts);
    return result;
}

// The brute-force completeness of @p shape's membrane, read from the design
// alone: its band pixels fall into 36 sectors of 10 degrees around the centroid
// of the nucleus's pixels, taken as offsets from the anchor pixel; a sector
// holds when @p plane has a sample other than NaN on it and is stained when the
// mean of those is at least @p threshold. The stained share of the holding
// sectors, whose number goes to @p holding; NaN when none holds.
double referenceCompleteness(const std::vector<int32_t>& reference, const Layout& layout, int32_t shape, int32_t width,
                             const Plane& plane, double threshold, int64_t anchorX, int64_t anchorY,
                             int32_t* holding = nullptr) {
    int64_t nucleusPixels = 0;
    int64_t sumX = 0;
    int64_t sumY = 0;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (layout.shapeAt(x, y) == shape && reference[static_cast<size_t>(y * layout.width() + x)] == shape) {
                ++nucleusPixels;
                sumX += x - anchorX;
                sumY += y - anchorY;
            }
        }
    }
    const double centroidX = static_cast<double>(sumX) / static_cast<double>(nucleusPixels);
    const double centroidY = static_cast<double>(sumY) / static_cast<double>(nucleusPixels);
    const double pi = std::acos(-1.0);
    std::vector<std::vector<double>> sectors(36);
    for (const int64_t i : referenceBand(reference, layout, shape, width)) {
        const int64_t x = i % layout.width();
        const int64_t y = i / layout.width();
        const double v = plane(x, y);
        if (std::isnan(v)) {
            continue;
        }
        const double angle = std::atan2(static_cast<double>(y - anchorY) - centroidY,
                                        static_cast<double>(x - anchorX) - centroidX);
        const int32_t k = static_cast<int32_t>(std::floor(36.0 * (angle + pi) / (2.0 * pi)));
        sectors[static_cast<size_t>(std::min(std::max(k, 0), 35))].push_back(v);
    }
    int32_t held = 0;
    int32_t stained = 0;
    for (const std::vector<double>& samples : sectors) {
        if (samples.empty()) {
            continue;
        }
        double sum = 0.0;
        for (const double v : samples) {
            sum += v;
        }
        ++held;
        stained += sum / static_cast<double>(samples.size()) >= threshold ? 1 : 0;
    }
    if (holding != nullptr) {
        *holding = held;
    }
    return held > 0 ? static_cast<double>(stained) / static_cast<double>(held)
                    : std::numeric_limits<double>::quiet_NaN();
}

// The completeness of a layout's shape 0 by that rule, at width 2.
double completenessOfFirst(const std::vector<int32_t>& reference, const Layout& layout, const Plane& plane,
                           double threshold, int32_t* holding = nullptr) {
    const int64_t anchor = layout.anchor(0);
    return referenceCompleteness(reference, layout, 0, 2, plane, threshold, anchor & ((int64_t(1) << 31) - 1),
                                 anchor >> 31, holding);
}

} // namespace

TEST(ExpandCells, MembraneWidthOneIsTheOutline) {
    // At width 1 the band is the pixels outside the nucleus with one of their
    // 8 neighbours outside the cell.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    const auto inCell = [&](int64_t x, int64_t y) {
        return reference[static_cast<size_t>(y * layout.width() + x)] == 0;
    };
    size_t outline = 0;
    for (int64_t y = 1; y < layout.height() - 1; ++y) {
        for (int64_t x = 1; x < layout.width() - 1; ++x) {
            const bool whole = inCell(x - 1, y - 1) && inCell(x, y - 1) && inCell(x + 1, y - 1) && inCell(x - 1, y) &&
                               inCell(x + 1, y) && inCell(x - 1, y + 1) && inCell(x, y + 1) && inCell(x + 1, y + 1);
            outline += inCell(x, y) && layout.shapeAt(x, y) != 0 && !whole ? 1 : 0;
        }
    }
    ASSERT_EQ(referenceBand(reference, layout, 0, 1).size(), outline);
    expectMembraneOfOneDisc(1);
}

TEST(ExpandCells, MembraneWidthThreeMatchesTheBruteForceBand) { expectMembraneOfOneDisc(3); }

TEST(ExpandCells, TwoTouchingCellsHaveMembraneAlongTheirBorder) {
    const Layout layout(96, 80, {disc(40, 40, 5), disc(54, 40, 5)});
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 8, 20, kNothingBlocked);
    for (int32_t s = 0; s < 2; ++s) {
        // The band of the same disc grown alone, less what the neighbour took:
        // what the cell's membrane would be were the shared border not one.
        const Layout alone(96, 80, {s == 0 ? disc(40, 40, 5) : disc(54, 40, 5)});
        int64_t withoutBorder = 0;
        for (const int64_t i : referenceBand(referenceCells(alone, 8, 20, kNothingBlocked), alone, 0, 2)) {
            withoutBorder += reference[static_cast<size_t>(i)] == s ? 1 : 0;
        }
        const HandCell hand = handCell(reference, layout, s, 2);
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = "shape " + std::to_string(s) + ", tile " + std::to_string(tileSize);
            const Cells cells =
                runOnColumnsAndRows(layout, cellParameters(8, 20).membraneWidthPx(2), {{"nuclei", &raw}}, tileSize);
            const ObjectRecord* cell = cellOf(cells, layout, s);
            ASSERT_NE(cell, nullptr) << label;
            expectMembrane(*cell, hand, label);
            EXPECT_GT(measurement(*cell, "membrane.area"), static_cast<double>(withoutBorder)) << label;
        }
    }
}

TEST(ExpandCells, MembraneRunsAlongALimitCutAndTheLevelEdge) {
    // Cell 0 would reach column -6, so the level's edge cuts it at column 0.
    // The limit cuts cell 1 at column 47 and leaves a hole in it at (40, 33).
    const Layout layout(64, 48, {disc(6, 24, 4), disc(40, 24, 4)});
    ts::AnchorSource raw = layout.raw();
    const auto blocked = [](int64_t x, int64_t y) { return x >= 47 || (x == 40 && y == 33); };
    ts::AnchorSource limit([blocked](int64_t x, int64_t y) -> int64_t { return blocked(x, y) ? 0 : 1; },
                           DataType::UInt16);
    const std::vector<int32_t> reference = referenceCells(layout, 8, 20, blocked);
    // A pixel of each on the cut, and one inside cell 1 that only the hole
    // makes membrane.
    ASSERT_EQ(referenceBand(reference, layout, 0, 2).count(24 * 64 + 0), 1u);
    ASSERT_EQ(referenceBand(reference, layout, 1, 2).count(24 * 64 + 46), 1u);
    ASSERT_EQ(referenceBand(reference, layout, 1, 2).count(31 * 64 + 40), 1u);
    for (const int32_t tileSize : {256, 16}) {
        const Cells cells = runOnColumnsAndRows(layout, cellParameters(8, 20).limit("tissue").membraneWidthPx(2),
                                                {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        for (int32_t s = 0; s < 2; ++s) {
            const std::string label = "shape " + std::to_string(s) + ", tile " + std::to_string(tileSize);
            const ObjectRecord* cell = cellOf(cells, layout, s);
            ASSERT_NE(cell, nullptr) << label;
            expectMembrane(*cell, handCell(reference, layout, s, 2), label);
        }
    }
}

TEST(ExpandCells, MembraneWiderThanTheCellLeavesNoCytoplasm) {
    const Layout layout(64, 48, {disc(30, 24, 4)});
    ts::AnchorSource raw = layout.raw();
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnColumnsAndRows(
            layout, cellParameters(4, 20).measurements(standardAndIntegrated()).membraneWidthPx(12),
            {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const ObjectRecord& cell = cells.objects[0];
        ASSERT_TRUE(has(cell, "cytoplasm.area")) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), 0.0) << label;
        EXPECT_FALSE(has(cell, planeMean("cytoplasm", 0))) << label;
        EXPECT_FALSE(has(cell, "cytoplasm.plane.0.integrated")) << label;
        EXPECT_GT(measurement(cell, "membrane.area"), 0.0) << label;
        EXPECT_EQ(measurement(cell, "membrane.area"), measurement(cell, "area") - measurement(cell, "nucleus.area"))
            << label;
    }
}

TEST(ExpandCells, MembraneIntegratedIsOptIn) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const HandCell hand = handCell(referenceCells(layout, 4, 20, kNothingBlocked), layout, 0, 2);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const ExpandCellsParameters standard = cellParameters(4, 20).membraneWidthPx(2);
        const Cells without = runOnColumnsAndRows(layout, standard, {{"nuclei", &raw}}, tileSize);
        const Cells with = runOnColumnsAndRows(
            layout, ExpandCellsParameters(standard).measurements(standardAndIntegrated()), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(without.objects.size(), 1u) << label;
        ASSERT_EQ(with.objects.size(), 1u) << label;
        for (int32_t p = 0; p < 2; ++p) {
            const std::string plane = ".plane." + std::to_string(p) + ".integrated";
            EXPECT_FALSE(has(without.objects[0], "membrane" + plane)) << label;
            EXPECT_EQ(measurement(with.objects[0], ("membrane" + plane).c_str()), hand.membrane.sum[p]) << label;
            EXPECT_EQ(measurement(with.objects[0], ("cytoplasm" + plane).c_str()), hand.cytoplasm.sum[p]) << label;
            EXPECT_EQ(unitOf(with.objects[0], ("membrane" + plane).c_str()), MeasurementUnit::Intensity) << label;
        }
    }
}

TEST(ExpandCells, AnInfiniteMembraneSampleLeavesTheCytoplasmFinite) {
    // Each compartment is summed over its own pixels: the cytoplasm taken as
    // the rest less the membrane would be infinity less infinity here.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const std::vector<int32_t> reference = referenceCells(layout, 4, 20, kNothingBlocked);
    const HandCell hand = handCell(reference, layout, 0, 2);
    const int64_t infinite = *referenceBand(reference, layout, 0, 2).begin();
    const Plane plane = [infinite](int64_t x, int64_t y) {
        return y * 64 + x == infinite ? std::numeric_limits<double>::infinity() : 7.0;
    };
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells =
            runOnPlane(layout, plane, cellParameters(4, 20).membraneWidthPx(2), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const ObjectRecord& cell = cells.objects[0];
        EXPECT_EQ(measurement(cell, planeMean("cytoplasm", 0).c_str()), 7.0) << label;
        EXPECT_EQ(measurement(cell, planeMean("membrane", 0).c_str()), std::numeric_limits<double>::infinity())
            << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), static_cast<double>(hand.cytoplasm.pixels)) << label;
        EXPECT_EQ(measurement(cell, "membrane.area"), static_cast<double>(hand.membrane.pixels)) << label;
    }
}

TEST(ExpandCells, CompletenessOfAHalfStainedRing) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const Plane plane = [](int64_t x, int64_t) { return x >= 30 ? 1.0 : 0.0; };
    int32_t holding = 0;
    const double expected =
        completenessOfFirst(referenceCells(layout, 4, 20, kNothingBlocked), layout, plane, 0.5, &holding);
    ASSERT_EQ(holding, 36);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnPlane(layout, plane, cellParameters(4, 20).membraneWidthPx(2).membraneThreshold(0.5),
                                       {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const double completeness = measurement(cells.objects[0], "membrane.completeness");
        EXPECT_EQ(completeness, expected) << label;
        EXPECT_GE(completeness, 0.5 - 2.0 / 36.0) << label;
        EXPECT_LE(completeness, 0.5 + 2.0 / 36.0) << label;
        EXPECT_EQ(unitOf(cells.objects[0], "membrane.completeness"), MeasurementUnit::Dimensionless) << label;
    }
}

TEST(ExpandCells, CompletenessIsAroundTheNucleusCentroid) {
    // An L, whose centroid is no pixel centre and not the centre of its box.
    Shape corner = rect(24, 16, 4, 14);
    corner.rects.push_back(Rect64{24, 26, 12, 4});
    const Layout layout(64, 48, {corner});
    ts::AnchorSource raw = layout.raw();
    const Plane plane = [](int64_t x, int64_t) { return x >= 26 ? 1.0 : 0.0; };
    const double expected = completenessOfFirst(referenceCells(layout, 4, 20, kNothingBlocked), layout, plane, 0.5);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnPlane(layout, plane, cellParameters(4, 20).membraneWidthPx(2).membraneThreshold(0.5),
                                       {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        EXPECT_EQ(measurement(cells.objects[0], "membrane.completeness"), expected) << label;
    }
}

TEST(ExpandCells, CompletenessIsOneAndZeroAtTheExtremes) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    struct Case {
        double value;
        double threshold;
        double completeness;
    };
    // The last: a mean at the threshold is stained.
    for (const Case& c : {Case{1.0, 0.5, 1.0}, Case{0.0, 0.5, 0.0}, Case{0.0, 0.0, 1.0}}) {
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = "value " + std::to_string(c.value) + ", threshold " +
                                      std::to_string(c.threshold) + ", tile " + std::to_string(tileSize);
            const Cells cells = runOnPlane(layout, [&c](int64_t, int64_t) { return c.value; },
                                           cellParameters(4, 20).membraneWidthPx(2).membraneThreshold(c.threshold),
                                           {{"nuclei", &raw}}, tileSize);
            ASSERT_EQ(cells.objects.size(), 1u) << label;
            EXPECT_EQ(measurement(cells.objects[0], "membrane.completeness"), c.completeness) << label;
        }
    }
}

TEST(ExpandCells, CompletenessReadsTheChosenPlane) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const auto scene = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32, slideio::DataType::DT_Float32},
        [](int channel, int64_t, int64_t) { return static_cast<double>(channel); });
    for (const int32_t plane : {0, 1}) {
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = "plane " + std::to_string(plane) + ", tile " + std::to_string(tileSize);
            PipelineSpec spec;
            spec.then(makeExpandCells(
                cellParameters(4, 20).membraneWidthPx(2).membranePlane(plane).membraneThreshold(0.5)));
            const std::vector<ObjectRecord> objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
            ASSERT_EQ(objects.size(), 1u) << label;
            EXPECT_EQ(measurement(objects[0], "membrane.completeness"), static_cast<double>(plane)) << label;
        }
    }
}

TEST(ExpandCells, SectorsTheNucleusFillsDropOut) {
    // The limit starts within the nucleus's last column, so on the right the
    // cell's boundary is the nucleus's own and those sectors hold no band.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const auto blocked = [](int64_t x, int64_t) { return x > 35; };
    ts::AnchorSource limit([blocked](int64_t x, int64_t y) -> int64_t { return blocked(x, y) ? 0 : 1; },
                           DataType::UInt16);
    const Plane plane = [](int64_t x, int64_t) { return x >= 30 ? 1.0 : 0.0; };
    int32_t holding = 0;
    const double expected =
        completenessOfFirst(referenceCells(layout, 4, 20, blocked), layout, plane, 0.5, &holding);
    ASSERT_GT(holding, 0);
    ASSERT_LT(holding, 36);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnPlane(
            layout, plane, cellParameters(4, 20).limit("tissue").membraneWidthPx(2).membraneThreshold(0.5),
            {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        EXPECT_EQ(measurement(cells.objects[0], "membrane.completeness"), expected) << label;
    }
}

TEST(ExpandCells, ACutByTheLimitIsJudged) {
    // The limit cuts the cell 2 pixels right of the nucleus, whose last column
    // is 36; the band along the cut, columns 37 and 38, is all that is unstained.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const auto blocked = [](int64_t x, int64_t) { return x > 38; };
    ts::AnchorSource limit([blocked](int64_t x, int64_t y) -> int64_t { return blocked(x, y) ? 0 : 1; },
                           DataType::UInt16);
    const Plane plane = [](int64_t x, int64_t) { return x >= 37 ? 0.0 : 1.0; };
    int32_t holding = 0;
    const double expected =
        completenessOfFirst(referenceCells(layout, 4, 20, blocked), layout, plane, 0.5, &holding);
    ASSERT_EQ(holding, 36);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnPlane(
            layout, plane, cellParameters(4, 20).limit("tissue").membraneWidthPx(2).membraneThreshold(0.5),
            {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const double completeness = measurement(cells.objects[0], "membrane.completeness");
        EXPECT_EQ(completeness, expected) << label;
        EXPECT_GT(completeness, 0.0) << label;
        EXPECT_LT(completeness, 1.0) << label;
    }
}

TEST(ExpandCells, CompletenessIsAbsentWithoutASampleOrAThreshold) {
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const std::set<int64_t> band = referenceBand(referenceCells(layout, 4, 20, kNothingBlocked), layout, 0, 2);
    const Plane ones = [](int64_t, int64_t) { return 1.0; };
    const Plane nanBand = [band](int64_t x, int64_t y) {
        return band.count(y * 64 + x) != 0 ? std::numeric_limits<double>::quiet_NaN() : 1.0;
    };
    ts::AnchorSource nothing([](int64_t, int64_t) -> int64_t { return 0; }, DataType::UInt16);
    const ExpandCellsParameters width = cellParameters(4, 20).membraneWidthPx(2);
    const ExpandCellsParameters both = ExpandCellsParameters(width).membraneThreshold(0.5);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells present = runOnPlane(layout, ones, both, {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(present.objects.size(), 1u) << label;
        EXPECT_TRUE(has(present.objects[0], "membrane.completeness")) << label;

        const Cells noSample = runOnPlane(layout, nanBand, both, {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(noSample.objects.size(), 1u) << label;
        EXPECT_GT(measurement(noSample.objects[0], "membrane.area"), 0.0) << label;
        EXPECT_FALSE(has(noSample.objects[0], "membrane.completeness")) << label;

        const Cells noThreshold = runOnPlane(layout, ones, width, {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(noThreshold.objects.size(), 1u) << label;
        EXPECT_TRUE(has(noThreshold.objects[0], planeMean("membrane", 0))) << label;
        EXPECT_FALSE(has(noThreshold.objects[0], "membrane.completeness")) << label;

        // Outside the limit the cell is its nucleus, which is never membrane.
        const Cells nucleusOnly = runOnPlane(layout, ones, ExpandCellsParameters(both).limit("tissue"),
                                             {{"nuclei", &raw}, {"tissue", &nothing}}, tileSize);
        ASSERT_EQ(nucleusOnly.objects.size(), 1u) << label;
        EXPECT_EQ(measurement(nucleusOnly.objects[0], "membrane.area"), 0.0) << label;
        EXPECT_FALSE(has(nucleusOnly.objects[0], planeMean("membrane", 0))) << label;
        EXPECT_FALSE(has(nucleusOnly.objects[0], "membrane.completeness")) << label;
    }
}

TEST(ExpandCells, CompletenessIsAbsentWithoutANucleusPixel) {
    // A raster whose anchor lies diagonally off its nucleus, all but that pixel
    // blocked: growth gives the pixel to the nucleus, no 4-connected path joins
    // them, and the cell is the pixel alone, with no centroid to look from.
    const Layout layout(64, 48, {rect(30, 24, 4, 4)});
    ts::AnchorSource raw([layout](int64_t x, int64_t y) -> int64_t {
        return layout.shapeAt(x, y) == 0 ? ts::packedPixel(29, 23) : -1;
    });
    ts::AnchorSource limit([](int64_t x, int64_t y) -> int64_t { return x == 29 && y == 23 ? 1 : 0; },
                           DataType::UInt16);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells = runOnPlane(layout, [](int64_t, int64_t) { return 1.0; },
                                       cellParameters(4, 20).limit("tissue").membraneWidthPx(2).membraneThreshold(0.5),
                                       {{"nuclei", &raw}, {"tissue", &limit}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const ObjectRecord& cell = cells.objects[0];
        EXPECT_EQ(measurement(cell, "nucleus.area"), 0.0) << label;
        EXPECT_EQ(measurement(cell, "membrane.area"), 1.0) << label;
        EXPECT_FALSE(has(cell, "membrane.completeness")) << label;
    }
}

namespace {

// How many of the cells have a completeness strictly between 0 and 1, so that
// some of their sectors are stained and some are not.
int64_t partlyStained(const Cells& cells) {
    return std::count_if(cells.objects.begin(), cells.objects.end(), [](const ObjectRecord& cell) {
        const double completeness = measurement(cell, "membrane.completeness");
        return completeness > 0.0 && completeness < 1.0;
    });
}

} // namespace

TEST(ExpandCells, MembraneTilingInvariantAtThreeSizes) {
    // The scene of TilingInvariantAtThreeSizes, whose cells cross every seam;
    // a width changes no cell. The plane rises from 0 to about 330 across the
    // level, so the threshold cuts through a few cells.
    const Layout layout = seamLayout();
    ts::AnchorSource raw = layout.raw();
    const Plane texture = [](int64_t x, int64_t y) {
        return static_cast<double>(static_cast<float>(static_cast<double>(x) * 0.37 + static_cast<double>(y) * 0.11));
    };
    const auto runAt = [&](int32_t tileSize) {
        return runOnPlane(layout, texture, cellParameters(12, 40).membraneWidthPx(3).membraneThreshold(40.0),
                          {{"nuclei", &raw}}, tileSize);
    };
    const Cells reference = runAt(kWholeLevel);
    ASSERT_FALSE(reference.objects.empty());
    for (const ObjectRecord& cell : reference.objects) {
        EXPECT_GT(measurement(cell, "membrane.area"), 0.0);
        EXPECT_TRUE(has(cell, "membrane.completeness"));
    }
    EXPECT_GT(partlyStained(reference), 0);
    for (const int32_t tile : kSeamTileSizes) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
        EXPECT_EQ(tiled.counts.oversize, reference.counts.oversize) << label;
    }
}

namespace {

// ts::AnchorSource's Int64 raster for a level of a known, non-integer scale.
// That class takes the scale from the block's level-0 rect, whose rounded sides
// put the origin a pixel off for some blocks (at 1.25, one of 447 pixels from
// level pixel 162). The blocks the W = 3 test below asks for, up to 441 pixels
// wide at 257-pixel tiles, are not among them. A known scale of at least 1 gives
// the level pixel exactly for every block: the rect's origin is within half a
// level-0 pixel of it.
class ScaledAnchorSource : public TileRasterSource {
public:
    ScaledAnchorSource(std::function<int64_t(int64_t, int64_t)> value, double scale)
        : value_(std::move(value)), scale_(scale) {}

    void fillTile(BlockView& out) override {
        const Rect64 rect = out.slideRect();
        const int64_t originX = std::llround(static_cast<double>(rect.x) / scale_);
        const int64_t originY = std::llround(static_cast<double>(rect.y) / scale_);
        for (int64_t y = 0; y < out.height(); ++y) {
            auto* row = static_cast<uint8_t*>(out.planeData(0)) + y * out.planeRowStrideBytes(0);
            for (int64_t x = 0; x < out.width(); ++x) {
                const int64_t v = value_(originX + x, originY + y);
                std::memcpy(row + x * static_cast<int64_t>(sizeof v), &v, sizeof v);
            }
        }
    }
    DataType planeType() const override { return DataType::Int64; }
    int32_t planeCount() const override { return 1; }

private:
    std::function<int64_t(int64_t, int64_t)> value_;
    double scale_;
};

} // namespace

TEST(ExpandCells, MembraneNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize) {
    // The nuclei of NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize, 1.25
    // level-0 pixels per level pixel, on a plane whose sums are not exact and
    // which passes the threshold inside the cells of nuclei 0 and 3.
    const Layout layout(320, 96, {rect(257, 41, 8, 8), rect(103, 20, 6, 6), rect(109, 21, 6, 6), rect(65, 65, 8, 8)});
    const auto level0 = [](int64_t v) { return static_cast<int64_t>(std::llround(1.25 * static_cast<double>(v))); };
    std::vector<int64_t> anchors0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const int64_t anchor = layout.anchor(s);
        anchors0.push_back(ts::packedPixel(level0(anchor & ((int64_t(1) << 31) - 1)), level0(anchor >> 31)));
    }
    ScaledAnchorSource raw(
        [layout, anchors0](int64_t x, int64_t y) -> int64_t {
            const int32_t s = layout.shapeAt(x, y);
            return s < 0 ? -1 : anchors0[static_cast<size_t>(s)];
        },
        1.25);
    const auto scene = ts::makeSyntheticScene(
        {{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float64}, [](int, int64_t x, int64_t y) {
            return 0.1 * static_cast<double>(x) + 0.7 * static_cast<double>(y);
        });
    const auto runAt = [&](int32_t tileSize) {
        PipelineSpec spec;
        spec.then(makeExpandCells(cellParameters(6, 40).membraneWidthPx(3).membraneThreshold(56.0)));
        spec.analysisLevel(1);
        Cells result;
        result.objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &result.provenance,
                                            nullptr, &result.counts);
        return result;
    };
    std::vector<int64_t> expected = anchors0;
    std::sort(expected.begin(), expected.end());

    const Cells reference = runAt(512);
    std::vector<int64_t> tags = reference.provenance;
    std::sort(tags.begin(), tags.end());
    EXPECT_EQ(tags, expected) << "the whole level";
    for (const ObjectRecord& cell : reference.objects) {
        EXPECT_GT(measurement(cell, "membrane.area"), 0.0);
        EXPECT_TRUE(has(cell, "membrane.completeness"));
    }
    EXPECT_GT(partlyStained(reference), 0);
    for (const int32_t tile : {257, 65}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
    }
}

TEST(ExpandCells, NoWidthLeavesEveryNumberAsBefore) {
    // The nuclei of NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize, 1.25
    // level-0 pixels per level pixel, on a plane whose sums are not exact, so
    // that adding in another order would show.
    const Layout layout(320, 96, {rect(257, 41, 8, 8), rect(103, 20, 6, 6), rect(109, 21, 6, 6), rect(65, 65, 8, 8)});
    const auto level0 = [](int64_t v) { return static_cast<int64_t>(std::llround(1.25 * static_cast<double>(v))); };
    std::vector<int64_t> anchors0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const int64_t anchor = layout.anchor(s);
        anchors0.push_back(ts::packedPixel(level0(anchor & ((int64_t(1) << 31) - 1)), level0(anchor >> 31)));
    }
    ts::AnchorSource raw([layout, anchors0](int64_t x, int64_t y) -> int64_t {
        const int32_t s = layout.shapeAt(x, y);
        return s < 0 ? -1 : anchors0[static_cast<size_t>(s)];
    });
    const auto scene = ts::makeSyntheticScene(
        {{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float64}, [](int, int64_t x, int64_t y) {
            return 0.1 * static_cast<double>(x) + 0.7 * static_cast<double>(y);
        });
    const auto runAt = [&](const ExpandCellsParameters& parameters, int32_t tileSize) {
        PipelineSpec spec;
        spec.then(makeExpandCells(ExpandCellsParameters(parameters).measurements(standardAndIntegrated())));
        spec.analysisLevel(1);
        return ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
    };
    const auto startsWith = [](const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; };
    for (const int32_t tileSize : {512, 65}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const std::vector<ObjectRecord> without = runAt(cellParameters(6, 40), tileSize);
        const std::vector<ObjectRecord> with = runAt(cellParameters(6, 40).membraneWidthPx(3), tileSize);
        ASSERT_EQ(without.size(), 4u) << label;
        ASSERT_EQ(with.size(), without.size()) << label;
        for (size_t c = 0; c < without.size(); ++c) {
            const MeasurementSet& set = without[c].measurements();
            int32_t compared = 0;
            for (int32_t i = 0; i < set.count(); ++i) {
                const std::string name = set.at(i).name();
                EXPECT_FALSE(startsWith(name, "membrane.")) << label << ": " << name;
                if (startsWith(name, "nucleus.") || startsWith(name, "cell.")) {
                    EXPECT_EQ(measurement(with[c], name.c_str()), set.at(i).value()) << label << ": " << name;
                    ++compared;
                }
            }
            // nucleus.area and .fraction, and the mean and the integrated
            // intensity of the nucleus and of the cell.
            EXPECT_EQ(compared, 6) << label;
            EXPECT_GT(measurement(with[c], "membrane.area"), 0.0) << label;
            EXPECT_EQ(measurement(with[c], "membrane.area") + measurement(with[c], "cytoplasm.area"),
                      measurement(without[c], "cytoplasm.area"))
                << label;
        }
    }
}

TEST(ExpandCells, MovedFromParametersAreRefused) {
    ExpandCellsParameters parameters = cellParameters(4, 16).growth(CellGrowth::Propagation).intensityWeight(0.5);
    const ExpandCellsParameters taken(std::move(parameters));
    EXPECT_EQ(taken.growth(), CellGrowth::Propagation);
    EXPECT_EQ(taken.intensityWeight(), 0.5);
    const std::pair<const char*, std::function<void()>> calls[] = {
        {"nuclei", [&] { parameters.nuclei("nuclei"); }},
        {"radiusPx", [&] { parameters.radiusPx(4); }},
        {"maximumNucleusSizePx", [&] { parameters.maximumNucleusSizePx(16); }},
        {"limit", [&] { parameters.limit("tissue"); }},
        {"growth", [&] { parameters.growth(CellGrowth::Propagation); }},
        {"growth getter", [&] { parameters.growth(); }},
        {"intensityWeight", [&] { parameters.intensityWeight(1.0); }},
        {"hasIntensityWeight", [&] { parameters.hasIntensityWeight(); }},
        {"intensityWeight getter", [&] { parameters.intensityWeight(); }},
        {"intensityCeiling", [&] { parameters.intensityCeiling(1.0); }},
        {"hasIntensityCeiling", [&] { parameters.hasIntensityCeiling(); }},
        {"intensityCeiling getter", [&] { parameters.intensityCeiling(); }},
        {"membraneWidthPx", [&] { parameters.membraneWidthPx(3); }},
        {"hasMembraneWidthPx", [&] { parameters.hasMembraneWidthPx(); }},
        {"membraneWidthPx getter", [&] { parameters.membraneWidthPx(); }},
        {"membranePlane", [&] { parameters.membranePlane(1); }},
        {"membranePlane getter", [&] { parameters.membranePlane(); }},
        {"membraneThreshold", [&] { parameters.membraneThreshold(0.5); }},
        {"hasMembraneThreshold", [&] { parameters.hasMembraneThreshold(); }},
        {"membraneThreshold getter", [&] { parameters.membraneThreshold(); }},
        {"containsEdges", [&] { parameters.containsEdges(false); }},
        {"measurements", [&] { parameters.measurements(MeasurementSelection::geometryOnly()); }},
        {"targetLayer", [&] { parameters.targetLayer("cells"); }}};
    for (const auto& call : calls) {
        EXPECT_THROW(call.second(), InvalidArgumentError) << call.first;
        EXPECT_EQ(failureOf(call.second), "ExpandCellsParameters: the parameters were moved from") << call.first;
    }
    EXPECT_THROW(makeExpandCells(parameters), InvalidArgumentError);
}

namespace {

ExpandCellsParameters propagationParameters(int32_t radius, int32_t size, double weight) {
    return cellParameters(radius, size).growth(CellGrowth::Propagation).intensityWeight(weight);
}

// The cost of the cheapest path between two pixels dx columns and dy rows
// apart with nothing between them, when every horizontal, vertical and
// diagonal step costs the same wherever it is taken: as many diagonal steps
// as fit, and the rest straight.
double freePathCost(int64_t dx, int64_t dy, double horizontal, double vertical, double diagonal) {
    const int64_t across = std::abs(dx);
    const int64_t down = std::abs(dy);
    const int64_t both = std::min(across, down);
    return static_cast<double>(both) * diagonal + static_cast<double>(across - both) * horizontal +
           static_cast<double>(down - both) * vertical;
}

// The path's length alone, as at weight 0: the octagonal distance.
double octagonalDistance(int64_t dx, int64_t dy) { return freePathCost(dx, dy, 1.0, 1.0, std::sqrt(2.0)); }

// The least cost(dx, dy) to pixel (x, y) from a pixel of @p shape.
double costFromShape(const Layout& layout, int32_t shape, int64_t x, int64_t y,
                     const std::function<double(int64_t, int64_t)>& cost) {
    const Rect64 box = layout.box(shape);
    double least = std::numeric_limits<double>::infinity();
    for (int64_t sy = box.y; sy < box.y + box.height; ++sy) {
        for (int64_t sx = box.x; sx < box.x + box.width; ++sx) {
            if (layout.shapeAt(sx, sy) == shape) {
                least = std::min(least, cost(x - sx, y - sy));
            }
        }
    }
    return least;
}

// The smallest and the largest column of a cell's pixels.
std::pair<int64_t, int64_t> columnsOf(const std::set<int64_t>& pixels, int64_t width) {
    std::pair<int64_t, int64_t> columns{width, -1};
    for (const int64_t pixel : pixels) {
        columns.first = std::min(columns.first, pixel % width);
        columns.second = std::max(columns.second, pixel % width);
    }
    return columns;
}

} // namespace

TEST(ExpandCells, PropagationStopsAtADimGap) {
    // Bright cytoplasm but for a dark line two columns wide, 60 and 61, nearer
    // the right nucleus, whose columns begin at 66; the left one's end at 34.
    const Layout layout(96, 64, {disc(30, 32, 4), disc(70, 32, 4)});
    ts::AnchorSource raw = layout.raw();
    const Plane plane = [](int64_t x, int64_t) { return x == 60 || x == 61 ? 0.0 : 1.0; };
    // radius / (2 * contrast), the rule the header gives.
    const double weight = 40.0 / (2.0 * 1.0);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        // Distance does not see the line: the cells meet at the bisector, whose
        // tied column goes to the left.
        const Cells straight = runOnPlane(layout, plane, cellParameters(40, 16), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(straight.objects.size(), 2u) << label;
        ASSERT_EQ(straight.provenance, (std::vector<int64_t>{layout.anchor(0), layout.anchor(1)})) << label;
        EXPECT_EQ(columnsOf(pixelsOf(straight.objects[0], layout.width()), layout.width()).second, 50) << label;
        EXPECT_EQ(columnsOf(pixelsOf(straight.objects[1], layout.width()), layout.width()).first, 51) << label;

        // Entering the line costs about 20. The left cell is there at 25 and
        // cannot; the right one can, and has too little left to climb out.
        const Cells cells =
            runOnPlane(layout, plane, propagationParameters(40, 16, weight), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 2u) << label;
        ASSERT_EQ(cells.provenance, straight.provenance) << label;
        EXPECT_EQ(columnsOf(pixelsOf(cells.objects[0], layout.width()), layout.width()).second, 59) << label;
        EXPECT_EQ(columnsOf(pixelsOf(cells.objects[1], layout.width()), layout.width()).first, 60) << label;
    }
}

TEST(ExpandCells, PropagationWeightZeroGrowsAnOctagon) {
    const Layout layout(64, 48, {disc(32, 24, 3)});
    ts::AnchorSource raw = layout.raw();
    std::set<int64_t> octagon;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (costFromShape(layout, 0, x, y, octagonalDistance) <= 10.0) {
                octagon.insert(y * layout.width() + x);
            }
        }
    }
    // Absent, the weight is 0.
    const ExpandCellsParameters unset = cellParameters(10, 16).growth(CellGrowth::Propagation);
    for (const ExpandCellsParameters& parameters : {propagationParameters(10, 16, 0.0), unset}) {
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = std::string(parameters.hasIntensityWeight() ? "weight 0" : "no weight") +
                                      ", tile " + std::to_string(tileSize);
            const Cells cells =
                runOnPlane(layout, [](int64_t, int64_t) { return 1.0; }, parameters, {{"nuclei", &raw}}, tileSize);
            ASSERT_EQ(cells.objects.size(), 1u) << label;
            EXPECT_EQ(pixelsOf(cells.objects[0], layout.width()), octagon) << label;
        }
    }
}

TEST(ExpandCells, PropagationDarkNucleusGrowsLikeAPaleOne) {
    // A nucleus on a flat plane of 1, its own pixels at 1 and then at 1000: what
    // the plane holds on a nucleus does not hold its cell back at any weight.
    const Layout layout(64, 48, {disc(32, 24, 4)});
    ts::AnchorSource raw = layout.raw();
    const Plane pale = [](int64_t, int64_t) { return 1.0; };
    const Plane dark = [&layout](int64_t x, int64_t y) { return layout.shapeAt(x, y) == 0 ? 1000.0 : 1.0; };
    std::set<int64_t> octagon;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (costFromShape(layout, 0, x, y, octagonalDistance) <= 12.0) {
                octagon.insert(y * layout.width() + x);
            }
        }
    }
    for (const double weight : {0.0, 1.0, 1000.0}) {
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = "weight " + std::to_string(weight) + ", tile " + std::to_string(tileSize);
            const ExpandCellsParameters parameters = propagationParameters(12, 16, weight);
            const Cells paleCells = runOnPlane(layout, pale, parameters, {{"nuclei", &raw}}, tileSize);
            const Cells darkCells = runOnPlane(layout, dark, parameters, {{"nuclei", &raw}}, tileSize);
            ASSERT_EQ(paleCells.objects.size(), 1u) << label;
            ASSERT_EQ(darkCells.objects.size(), 1u) << label;
            EXPECT_EQ(measurement(paleCells.objects[0], "nucleus.plane.0.mean"), 1.0) << label;
            EXPECT_EQ(measurement(darkCells.objects[0], "nucleus.plane.0.mean"), 1000.0) << label;
            const std::set<int64_t> darkPixels = pixelsOf(darkCells.objects[0], layout.width());
            EXPECT_EQ(darkPixels, pixelsOf(paleCells.objects[0], layout.width())) << label;
            EXPECT_EQ(darkPixels, octagon) << label;
        }
    }
}

TEST(ExpandCells, PropagationCeilingGrowsASoftDarkNucleusLikeAPaleOne) {
    // A nucleus at 1000 whose stain falls off outside its outline: 500 on the pixels
    // that touch it, 200 on those that touch these, 1 beyond.
    const Layout layout(64, 48, {disc(32, 24, 4)});
    ts::AnchorSource raw = layout.raw();
    // The chessboard distance to the nucleus: 0 on it, k in the k-th ring around it.
    const auto ringOf = [&layout](int64_t x, int64_t y) {
        return costFromShape(layout, 0, x, y, [](int64_t dx, int64_t dy) {
            return static_cast<double>(std::max(std::abs(dx), std::abs(dy)));
        });
    };
    const Plane pale = [](int64_t, int64_t) { return 1.0; };
    const Plane soft = [&ringOf](int64_t x, int64_t y) {
        const double ring = ringOf(x, y);
        return ring == 0.0 ? 1000.0 : ring == 1.0 ? 500.0 : ring == 2.0 ? 200.0 : 1.0;
    };
    // With the ceiling at the cytoplasm's 1 every sample counts as 1, so the cell is
    // what the path's length alone reaches. Without it the step out of the nucleus is
    // free of the weight, so the first ring is reached at 1 or sqrt(2); the next step
    // out costs at least sqrt(1 + (w * 300)^2), above the radius, 12, at either weight:
    // the cell is the nucleus and the first ring.
    std::set<int64_t> octagon;
    std::set<int64_t> rim;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (costFromShape(layout, 0, x, y, octagonalDistance) <= 12.0) {
                octagon.insert(y * layout.width() + x);
            }
            if (ringOf(x, y) <= 1.0) {
                rim.insert(y * layout.width() + x);
            }
        }
    }
    for (const double weight : {1.0, 1000.0}) {
        for (const int32_t tileSize : {256, 16}) {
            const std::string label = "weight " + std::to_string(weight) + ", tile " + std::to_string(tileSize);
            const ExpandCellsParameters plain = propagationParameters(12, 16, weight);
            const ExpandCellsParameters capped = propagationParameters(12, 16, weight).intensityCeiling(1.0);
            const Cells paleCells = runOnPlane(layout, pale, plain, {{"nuclei", &raw}}, tileSize);
            const Cells cappedCells = runOnPlane(layout, soft, capped, {{"nuclei", &raw}}, tileSize);
            const Cells plainCells = runOnPlane(layout, soft, plain, {{"nuclei", &raw}}, tileSize);
            ASSERT_EQ(paleCells.objects.size(), 1u) << label;
            ASSERT_EQ(cappedCells.objects.size(), 1u) << label;
            ASSERT_EQ(plainCells.objects.size(), 1u) << label;
            const std::set<int64_t> cappedPixels = pixelsOf(cappedCells.objects[0], layout.width());
            EXPECT_EQ(cappedPixels, pixelsOf(paleCells.objects[0], layout.width())) << label;
            EXPECT_EQ(cappedPixels, octagon) << label;
            EXPECT_EQ(pixelsOf(plainCells.objects[0], layout.width()), rim) << label;
            // The ceiling is for the cost only: what is measured is the plane.
            EXPECT_EQ(measurement(cappedCells.objects[0], "nucleus.plane.0.mean"), 1000.0) << label;
            EXPECT_GT(measurement(cappedCells.objects[0], "cytoplasm.plane.0.mean"), 1.0) << label;
        }
    }
}

TEST(ExpandCells, PropagationCeilingAtTheGapMovesTheBorderToTheMidline) {
    // The layout, plane and weight of PropagationStopsAtADimGap: cytoplasm at 1, a dark
    // line at 0 in columns 60 and 61.
    const Layout layout(96, 64, {disc(30, 32, 4), disc(70, 32, 4)});
    ts::AnchorSource raw = layout.raw();
    const Plane plane = [](int64_t x, int64_t) { return x == 60 || x == 61 ? 0.0 : 1.0; };
    // At the line's own value the ceiling leaves no contrast, so a cell is the pixels
    // whose octagonal distance to its nucleus is at most the radius and the smaller of
    // the two. The nuclei mirror each other about column 50, so that column ties and
    // goes to the smaller anchor, the left one: the border is 50/51.
    ASSERT_LT(layout.anchor(0), layout.anchor(1));
    std::set<int64_t> nearest[2];
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            const double left = costFromShape(layout, 0, x, y, octagonalDistance);
            const double right = costFromShape(layout, 1, x, y, octagonalDistance);
            if (std::min(left, right) <= 40.0) {
                nearest[x <= 50 ? 0 : 1].insert(y * layout.width() + x);
            }
        }
    }
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells level = runOnPlane(layout, plane, propagationParameters(40, 16, 20.0).intensityCeiling(0.0),
                                       {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(level.objects.size(), 2u) << label;
        ASSERT_EQ(level.provenance, (std::vector<int64_t>{layout.anchor(0), layout.anchor(1)})) << label;
        for (size_t i = 0; i < 2; ++i) {
            EXPECT_EQ(pixelsOf(level.objects[i], layout.width()), nearest[i]) << label << ", cell " << i;
        }
        EXPECT_EQ(columnsOf(nearest[0], layout.width()).second, 50);
        EXPECT_EQ(columnsOf(nearest[1], layout.width()).first, 51);

        // At the cytoplasm's value or above it the line keeps its whole contrast, and
        // the border is that of the run without a ceiling: the line's near edge, 59/60.
        const Cells plain =
            runOnPlane(layout, plane, propagationParameters(40, 16, 20.0), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(plain.objects.size(), 2u) << label;
        for (const double ceiling : {1.0, 2.0}) {
            const Cells above = runOnPlane(layout, plane, propagationParameters(40, 16, 20.0).intensityCeiling(ceiling),
                                           {{"nuclei", &raw}}, tileSize);
            ASSERT_EQ(above.objects.size(), 2u) << label << ", ceiling " << ceiling;
            EXPECT_EQ(columnsOf(pixelsOf(above.objects[0], layout.width()), layout.width()).second, 59)
                << label << ", ceiling " << ceiling;
            EXPECT_EQ(columnsOf(pixelsOf(above.objects[1], layout.width()), layout.width()).first, 60)
                << label << ", ceiling " << ceiling;
            for (size_t i = 0; i < 2; ++i) {
                EXPECT_EQ(pixelsOf(above.objects[i], layout.width()), pixelsOf(plain.objects[i], layout.width()))
                    << label << ", ceiling " << ceiling << ", cell " << i;
            }
        }
    }
}

TEST(ExpandCells, PropagationCeilingWithInfiniteSampleBlocks) {
    // A plane at 1 but for a wall at plus infinity, columns 40 and 41 over the whole
    // height: clamped it would count as 1 and be crossed. Blocking is judged on the
    // sample itself, so the cell is what the path's length reaches left of the wall (a
    // cheapest path to a pixel there never needs a column beyond both its ends).
    const Layout layout(64, 48, {disc(32, 24, 4)});
    ts::AnchorSource raw = layout.raw();
    const Plane plane = [](int64_t x, int64_t) {
        return x == 40 || x == 41 ? std::numeric_limits<double>::infinity() : 1.0;
    };
    std::set<int64_t> expected;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < 40; ++x) {
            if (costFromShape(layout, 0, x, y, octagonalDistance) <= 12.0) {
                expected.insert(y * layout.width() + x);
            }
        }
    }
    for (const int32_t tileSize : {256, 16}) {
        const Cells cells = runOnPlane(layout, plane, propagationParameters(12, 16, 1.0).intensityCeiling(1.0),
                                       {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << "tile " << tileSize;
        EXPECT_EQ(pixelsOf(cells.objects[0], layout.width()), expected) << "tile " << tileSize;
    }
}

TEST(ExpandCells, PropagationGoesAroundTheLimit) {
    // A wall at column 40, open from row 51 down, right of the nucleus. The
    // cheapest way to the opening costs about 31.
    const Layout layout(80, 64, {disc(30, 20, 4)});
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource limit([](int64_t x, int64_t y) -> int64_t { return x == 40 && y <= 50 ? 0 : 1; },
                           DataType::UInt16);
    const Rasters rasters = {{"nuclei", &raw}, {"tissue", &limit}};
    // Left of the wall and in the opening a path is free; right of the wall it
    // is one to a pixel of the opening and one from there.
    std::vector<double> opening(static_cast<size_t>(layout.height()), 0.0);
    for (int64_t y = 51; y < layout.height(); ++y) {
        opening[static_cast<size_t>(y)] = costFromShape(layout, 0, 40, y, octagonalDistance);
    }
    std::set<int64_t> expected;
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            double cost = std::numeric_limits<double>::infinity();
            if (x < 40 || (x == 40 && y >= 51)) {
                cost = costFromShape(layout, 0, x, y, octagonalDistance);
            } else if (x > 40) {
                for (int64_t g = 51; g < layout.height(); ++g) {
                    cost = std::min(cost, opening[static_cast<size_t>(g)] + octagonalDistance(x - 40, y - g));
                }
            }
            if (cost <= 40.0) {
                expected.insert(y * layout.width() + x);
            }
        }
    }
    const int64_t behind = 20 * layout.width() + 45;
    const int64_t through = 58 * layout.width() + 42;
    const auto flat = [](int64_t, int64_t) { return 1.0; };
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells =
            runOnPlane(layout, flat, propagationParameters(40, 16, 0.0).limit("tissue"), rasters, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const std::set<int64_t> pixels = pixelsOf(cells.objects[0], layout.width());
        EXPECT_EQ(pixels.count(behind), 0u) << label << ": 11 columns away across the wall, too far around it";
        EXPECT_EQ(pixels.count(through), 1u) << label << ": just past the opening";
        EXPECT_EQ(pixels, expected) << label;
        // Distance grows straight across the wall.
        const Cells straight = runOnPlane(layout, flat, cellParameters(40, 16).limit("tissue"), rasters, tileSize);
        ASSERT_EQ(straight.objects.size(), 1u) << label;
        EXPECT_EQ(pixelsOf(straight.objects[0], layout.width()).count(behind), 1u) << label;
    }
}

namespace {

// The cell of the only nucleus of @p layout at weight 0, from the rule alone:
// each open pixel's least path length from the nucleus over 8-neighbours, by
// relaxation until nothing changes; then the 4-connected piece of the pixels
// at most @p radius away that holds the nucleus.
std::set<int64_t> cellAroundWalls(const Layout& layout, double radius,
                                  const std::function<bool(int64_t, int64_t)>& blocked) {
    const int64_t width = layout.width();
    const int64_t height = layout.height();
    const auto at = [width](int64_t x, int64_t y) { return static_cast<size_t>(y * width + x); };
    std::vector<double> length(static_cast<size_t>(width * height), std::numeric_limits<double>::infinity());
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            if (layout.shapeAt(x, y) == 0) {
                length[at(x, y)] = 0.0;
            }
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                if (blocked(x, y)) {
                    continue;
                }
                for (int64_t ny = std::max<int64_t>(y - 1, 0); ny <= std::min(y + 1, height - 1); ++ny) {
                    for (int64_t nx = std::max<int64_t>(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx) {
                        const double through = length[at(nx, ny)] + octagonalDistance(nx - x, ny - y);
                        if (through < length[at(x, y)]) {
                            length[at(x, y)] = through;
                            changed = true;
                        }
                    }
                }
            }
        }
    }
    std::set<int64_t> cell;
    const int64_t anchor = layout.anchor(0);
    std::vector<std::pair<int64_t, int64_t>> stack{{anchor & ((int64_t(1) << 31) - 1), anchor >> 31}};
    while (!stack.empty()) {
        const auto [x, y] = stack.back();
        stack.pop_back();
        if (x < 0 || y < 0 || x >= width || y >= height || length[at(x, y)] > radius ||
            !cell.insert(y * width + x).second) {
            continue;
        }
        stack.insert(stack.end(), {{x + 1, y}, {x - 1, y}, {x, y + 1}, {x, y - 1}});
    }
    return cell;
}

} // namespace

TEST(ExpandCells, PropagationLeaksThroughADiagonalWall) {
    // A wall on the diagonal x = y - 10, rows 25 to 45, up and right of the
    // nucleus. Its pixels touch at corners only, so a diagonal step up and
    // right passes between two of them; with the diagonal x = y - 9 beside it
    // the wall is 4-connected and none does.
    const Layout layout(64, 64, {disc(20, 40, 3)});
    ts::AnchorSource raw = layout.raw();
    const auto thin = [](int64_t x, int64_t y) { return y >= 25 && y <= 45 && x - y == -10; };
    const auto solid = [](int64_t x, int64_t y) { return y >= 25 && y <= 45 && (x - y == -10 || x - y == -9); };
    ts::AnchorSource thinLimit([thin](int64_t x, int64_t y) -> int64_t { return thin(x, y) ? 0 : 1; },
                               DataType::UInt16);
    ts::AnchorSource solidLimit([solid](int64_t x, int64_t y) -> int64_t { return solid(x, y) ? 0 : 1; },
                                DataType::UInt16);
    const std::set<int64_t> leaked = cellAroundWalls(layout, 20.0, thin);
    const std::set<int64_t> stopped = cellAroundWalls(layout, 20.0, solid);
    // (30, 30) is 8 diagonal steps, about 11.3, from the nucleus pixel (22, 38)
    // through the wall, and more than 30 around either end of it. The leaked
    // pixels join the cell around the ends, so they stay in it.
    const int64_t beyond = 30 * layout.width() + 30;
    ASSERT_EQ(leaked.count(beyond), 1u) << "the reference itself";
    ASSERT_EQ(stopped.count(beyond), 0u) << "the reference itself";
    const auto flat = [](int64_t, int64_t) { return 1.0; };
    const ExpandCellsParameters parameters = propagationParameters(20, 16, 0.0).limit("tissue");
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells through =
            runOnPlane(layout, flat, parameters, {{"nuclei", &raw}, {"tissue", &thinLimit}}, tileSize);
        ASSERT_EQ(through.objects.size(), 1u) << label;
        EXPECT_EQ(pixelsOf(through.objects[0], layout.width()), leaked) << label << ", corners touching";
        const Cells held =
            runOnPlane(layout, flat, parameters, {{"nuclei", &raw}, {"tissue", &solidLimit}}, tileSize);
        ASSERT_EQ(held.objects.size(), 1u) << label;
        EXPECT_EQ(pixelsOf(held.objects[0], layout.width()), stopped) << label << ", 4-connected";
    }
}

TEST(ExpandCells, PropagationLeakTakesPixelsFromTheNeighbour) {
    // The walls of PropagationLeaksThroughADiagonalWall, now across the whole
    // level, with a second nucleus behind them. (28, 32) is 6 diagonal steps
    // from nucleus 0 through the corners and 10 from nucleus 1, so nucleus 0
    // takes it; cut off from nucleus 0's cell by the wall, it is in no cell.
    // Behind the 4-connected wall it is nucleus 1's.
    const Layout layout(64, 64, {disc(20, 40, 3), disc(40, 20, 3)});
    ts::AnchorSource raw = layout.raw();
    ts::AnchorSource thinLimit([](int64_t x, int64_t y) -> int64_t { return x - y == -10 ? 0 : 1; },
                               DataType::UInt16);
    ts::AnchorSource solidLimit([](int64_t x, int64_t y) -> int64_t { return x - y == -10 || x - y == -9 ? 0 : 1; },
                                DataType::UInt16);
    const int64_t taken = 32 * layout.width() + 28;
    const auto flat = [](int64_t, int64_t) { return 1.0; };
    const ExpandCellsParameters parameters = propagationParameters(20, 16, 0.0).limit("tissue");
    for (const int32_t tileSize : {256, 16}) {
        for (const bool leaks : {true, false}) {
            const std::string label =
                std::string(leaks ? "corners touching" : "4-connected") + ", tile " + std::to_string(tileSize);
            const Cells cells = runOnPlane(layout, flat, parameters,
                                           {{"nuclei", &raw}, {"tissue", leaks ? &thinLimit : &solidLimit}}, tileSize);
            ASSERT_EQ(cells.objects.size(), 2u) << label;
            for (size_t i = 0; i < 2; ++i) {
                const std::set<int64_t> pixels = pixelsOf(cells.objects[i], layout.width());
                const bool first = cells.provenance[i] == layout.anchor(0);
                EXPECT_EQ(pixels.count(taken), !first && !leaks ? 1u : 0u) << label << ", nucleus " << (first ? 0 : 1);
                for (const int64_t pixel : pixels) {
                    const int64_t diagonal = pixel % layout.width() - pixel / layout.width();
                    EXPECT_TRUE(first ? diagonal < -10 : diagonal > -10) << label << ": pixel " << pixel;
                }
            }
        }
    }
}

TEST(ExpandCells, PropagationNonFinitePlaneBlocks) {
    // A flat plane with NaN and infinite samples three columns or rows off the
    // nucleus, whose columns end at 37, and NaN on two of the nucleus's own
    // pixels, its centre and its rightmost.
    const Layout layout(64, 48, {disc(32, 24, 5)});
    ts::AnchorSource raw = layout.raw();
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kInfinity = std::numeric_limits<double>::infinity();
    const Plane plane = [](int64_t x, int64_t y) {
        if (y == 24 && (x == 40 || x == 32 || x == 37)) {
            return kNaN;
        }
        if (x == 32 && y == 32) {
            return kInfinity;
        }
        return x == 24 && y == 24 ? -kInfinity : 1.0;
    };
    const auto at = [&layout](int64_t x, int64_t y) { return y * layout.width() + x; };
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        const Cells cells =
            runOnPlane(layout, plane, propagationParameters(10, 16, 1.0), {{"nuclei", &raw}}, tileSize);
        ASSERT_EQ(cells.objects.size(), 1u) << label;
        const std::set<int64_t> pixels = pixelsOf(cells.objects[0], layout.width());
        EXPECT_EQ(pixels.count(at(40, 24)), 0u) << label << ": NaN";
        EXPECT_EQ(pixels.count(at(32, 32)), 0u) << label << ": infinity";
        EXPECT_EQ(pixels.count(at(24, 24)), 0u) << label << ": minus infinity";
        // Grown around, not through: the pixel behind the NaN is reached at a
        // detour's cost, and the one 10 columns out, which only the straight
        // path reaches, is not.
        EXPECT_EQ(pixels.count(at(41, 24)), 1u) << label;
        EXPECT_EQ(pixels.count(at(47, 24)), 0u) << label;
        for (int64_t y = 0; y < layout.height(); ++y) {
            for (int64_t x = 0; x < layout.width(); ++x) {
                if (layout.shapeAt(x, y) == 0) {
                    EXPECT_EQ(pixels.count(at(x, y)), 1u) << label << ": nucleus pixel (" << x << ", " << y << ")";
                }
            }
        }
        EXPECT_EQ(measurement(cells.objects[0], "cytoplasm.plane.0.mean"), 1.0) << label;
        EXPECT_EQ(measurement(cells.objects[0], "nucleus.plane.0.mean"), 1.0) << label;
    }
}

TEST(ExpandCells, PropagationCompartmentsMatchHandSums) {
    // The input of CompartmentMeasurementsMatchHandSums: plane 0, which the
    // paths run over, holds the column, plane 1 the row. At weight 1 a
    // horizontal step costs sqrt 2, a vertical one 1 and a diagonal one sqrt 3,
    // but for the first, out of the nucleus, which costs its length.
    const Layout layout(64, 48, {disc(30, 24, 6)});
    ts::AnchorSource raw = layout.raw();
    const auto scene = ts::makeSyntheticScene(
        {{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32, slideio::DataType::DT_Float32},
        [](int channel, int64_t x, int64_t y) { return static_cast<double>(channel == 0 ? x : y); });
    const auto cost = [](int64_t dx, int64_t dy) {
        if (dx == 0 && dy == 0) {
            return 0.0;
        }
        double least = std::numeric_limits<double>::infinity();
        for (int64_t sy = -1; sy <= 1; ++sy) {
            for (int64_t sx = -1; sx <= 1; ++sx) {
                if (sx != 0 || sy != 0) {
                    least = std::min(least, octagonalDistance(sx, sy) + freePathCost(dx - sx, dy - sy, std::sqrt(2.0),
                                                                                     1.0, std::sqrt(3.0)));
                }
            }
        }
        return least;
    };
    // [0] the nucleus, [1] the cytoplasm; per plane.
    std::set<int64_t> expected;
    int64_t counts[2] = {0, 0};
    double sums[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
    for (int64_t y = 0; y < layout.height(); ++y) {
        for (int64_t x = 0; x < layout.width(); ++x) {
            if (costFromShape(layout, 0, x, y, cost) > 4.0) {
                continue;
            }
            expected.insert(y * layout.width() + x);
            const int c = layout.shapeAt(x, y) == 0 ? 0 : 1;
            ++counts[c];
            sums[c][0] += static_cast<double>(x);
            sums[c][1] += static_cast<double>(y);
        }
    }
    ASSERT_GT(counts[1], 0);
    for (const int32_t tileSize : {256, 16}) {
        const std::string label = "tile " + std::to_string(tileSize);
        PipelineSpec spec;
        spec.then(makeExpandCells(propagationParameters(4, 20, 1.0)));
        const std::vector<ObjectRecord> objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}});
        ASSERT_EQ(objects.size(), 1u) << label;
        const ObjectRecord& cell = objects[0];
        EXPECT_EQ(pixelsOf(cell, layout.width()), expected) << label;
        EXPECT_EQ(measurement(cell, "area"), static_cast<double>(counts[0] + counts[1])) << label;
        EXPECT_EQ(measurement(cell, "nucleus.area"), static_cast<double>(counts[0])) << label;
        EXPECT_EQ(measurement(cell, "cytoplasm.area"), static_cast<double>(counts[1])) << label;
        EXPECT_EQ(measurement(cell, "nucleus.fraction"),
                  static_cast<double>(counts[0]) / static_cast<double>(counts[0] + counts[1]))
            << label;
        for (int32_t p = 0; p < 2; ++p) {
            const double nucleus = sums[0][p] / static_cast<double>(counts[0]);
            const double cytoplasm = sums[1][p] / static_cast<double>(counts[1]);
            const double whole = (sums[0][p] + sums[1][p]) / static_cast<double>(counts[0] + counts[1]);
            EXPECT_NEAR(measurement(cell, planeMean("nucleus", p).c_str()), nucleus, 1e-9) << label << ", " << p;
            EXPECT_NEAR(measurement(cell, planeMean("cytoplasm", p).c_str()), cytoplasm, 1e-9) << label << ", " << p;
            EXPECT_NEAR(measurement(cell, planeMean("cell", p).c_str()), whole, 1e-9) << label << ", " << p;
        }
    }
}

TEST(ExpandCells, PropagationTilingInvariantAtThreeSizes) {
    // The nuclei of TilingInvariantAtThreeSizes on a textured plane, and one on
    // row 100, a seam that no other cell reaches at this weight.
    // At weight 20 a step along the texture's steepest slope, about 0.1 a pixel,
    // costs more than twice its length.
    const Layout seams = seamLayout();
    std::vector<Shape> shapes;
    for (int32_t s = 0; s < seams.shapeCount(); ++s) {
        shapes.push_back(seams.shape(s));
    }
    shapes.push_back(disc(300, 100, 10));
    const Layout layout(kSeamSide, kSeamSide, std::move(shapes));
    ASSERT_FALSE(layout.shapesTouch());
    ts::AnchorSource raw = layout.raw();
    const Plane texture = [](int64_t x, int64_t y) {
        return static_cast<double>(static_cast<float>(0.5 + 0.5 * std::sin(static_cast<double>(x) * 0.21) *
                                                                std::cos(static_cast<double>(y) * 0.17)));
    };
    const auto runAt = [&](double weight, int32_t tileSize) {
        return runOnPlane(layout, texture, propagationParameters(12, 40, weight), {{"nuclei", &raw}}, tileSize);
    };
    int64_t grown = 0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const Rect64 box = layout.box(s);
        grown += box.width <= 40 && box.height <= 40 ? 1 : 0;
    }

    const Cells reference = runAt(20.0, kWholeLevel);
    ASSERT_EQ(static_cast<int64_t>(reference.objects.size()), grown);
    EXPECT_EQ(reference.counts.oversize, layout.shapeCount() - grown);
    // The texture shapes the cells: without a weight they are others. Matched
    // by nucleus, as cells of another shape can come in another order.
    const Cells unweighted = runAt(0.0, kWholeLevel);
    ASSERT_EQ(unweighted.objects.size(), reference.objects.size());
    int64_t reshaped = 0;
    for (size_t i = 0; i < reference.objects.size(); ++i) {
        const auto same =
            std::find(unweighted.provenance.begin(), unweighted.provenance.end(), reference.provenance[i]);
        ASSERT_NE(same, unweighted.provenance.end()) << reference.provenance[i];
        const ObjectRecord& other = unweighted.objects[static_cast<size_t>(same - unweighted.provenance.begin())];
        reshaped += measurement(reference.objects[i], "area") < measurement(other, "area") ? 1 : 0;
    }
    EXPECT_GT(reshaped, grown / 2);
    // Every seam of every tile size is crossed by a cell.
    for (const int32_t tile : kSeamTileSizes) {
        for (int64_t seam = tile; seam < kSeamSide; seam += tile) {
            bool column = false;
            bool row = false;
            for (const ObjectRecord& cell : reference.objects) {
                const Rect64 box = cell.geometry().boundingBox();
                column = column || crosses(box.x, box.width, seam);
                row = row || crosses(box.y, box.height, seam);
            }
            EXPECT_TRUE(column) << "no cell crosses column seam " << seam << " of " << tile;
            EXPECT_TRUE(row) << "no cell crosses row seam " << seam << " of " << tile;
        }
    }

    for (const int32_t tile : kSeamTileSizes) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(20.0, tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
        EXPECT_EQ(tiled.counts.oversize, reference.counts.oversize) << label;
    }
}

TEST(ExpandCells, PropagationMembraneTilingInvariantAtThreeSizes) {
    // The scene of PropagationTilingInvariantAtThreeSizes, whose cells the
    // texture shapes and which cross every seam. The texture runs from 0 to 1,
    // so the threshold is its middle.
    const Layout seams = seamLayout();
    std::vector<Shape> shapes;
    for (int32_t s = 0; s < seams.shapeCount(); ++s) {
        shapes.push_back(seams.shape(s));
    }
    shapes.push_back(disc(300, 100, 10));
    const Layout layout(kSeamSide, kSeamSide, std::move(shapes));
    ts::AnchorSource raw = layout.raw();
    const Plane texture = [](int64_t x, int64_t y) {
        return static_cast<double>(static_cast<float>(0.5 + 0.5 * std::sin(static_cast<double>(x) * 0.21) *
                                                                std::cos(static_cast<double>(y) * 0.17)));
    };
    const auto runAt = [&](int32_t tileSize) {
        return runOnPlane(layout, texture,
                          propagationParameters(12, 40, 20.0).membraneWidthPx(3).membraneThreshold(0.5),
                          {{"nuclei", &raw}}, tileSize);
    };
    const Cells reference = runAt(kWholeLevel);
    ASSERT_FALSE(reference.objects.empty());
    EXPECT_GT(partlyStained(reference), 0);
    for (const int32_t tile : kSeamTileSizes) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
        EXPECT_EQ(tiled.counts.oversize, reference.counts.oversize) << label;
    }
}

TEST(ExpandCells, PropagationNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize) {
    // The scene of NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize: 1.25
    // level-0 pixels per level pixel, nuclei on tile seams and touching. The
    // plane holds 150 on them, and elsewhere 200 on odd rows and 0 on even ones:
    // at weight 0.01 a step along a row costs its length, and one to the next
    // row sqrt 5 or more, but for the step off a nucleus, which costs its length.
    const Layout layout(320, 96, {rect(257, 41, 8, 8), rect(103, 20, 6, 6), rect(109, 21, 6, 6), rect(65, 65, 8, 8)});
    const auto level0 = [](int64_t v) { return static_cast<int64_t>(std::llround(1.25 * static_cast<double>(v))); };
    std::vector<int64_t> anchors0;
    for (int32_t s = 0; s < layout.shapeCount(); ++s) {
        const int64_t anchor = layout.anchor(s);
        anchors0.push_back(ts::packedPixel(level0(anchor & ((int64_t(1) << 31) - 1)), level0(anchor >> 31)));
    }
    ts::AnchorSource raw([layout, anchors0](int64_t x, int64_t y) -> int64_t {
        const int32_t s = layout.shapeAt(x, y);
        return s < 0 ? -1 : anchors0[static_cast<size_t>(s)];
    });
    const Layout copy = layout;
    const auto scene = ts::makeSyntheticScene({{400, 120, 0, 0}, {320, 96, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [copy](int, int64_t x, int64_t y) {
                                                  return copy.shapeAt(x, y) >= 0 ? 150.0 : y % 2 != 0 ? 200.0 : 0.0;
                                              });
    const auto runAt = [&](int32_t tileSize, double weight = 0.01) {
        PipelineSpec spec;
        spec.then(makeExpandCells(propagationParameters(6, 40, weight)));
        spec.analysisLevel(1);
        Cells result;
        result.objects = ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &result.provenance,
                                            nullptr, &result.counts);
        return result;
    };
    std::vector<int64_t> expected = anchors0;
    std::sort(expected.begin(), expected.end());

    const Cells reference = runAt(512);
    std::vector<int64_t> tags = reference.provenance;
    std::sort(tags.begin(), tags.end());
    EXPECT_EQ(tags, expected) << "the whole level";
    for (const ObjectRecord& cell : reference.objects) {
        EXPECT_GT(measurement(cell, "cytoplasm.area"), 0.0);
    }
    // Nucleus 0, alone: the whole radius, six pixels, out on each side.
    const auto alone = std::find(reference.provenance.begin(), reference.provenance.end(), anchors0[0]);
    ASSERT_NE(alone, reference.provenance.end());
    const ObjectRecord& aloneCell = reference.objects[static_cast<size_t>(alone - reference.provenance.begin())];
    EXPECT_EQ(aloneCell.geometry().boundingBox().width, level0(257 + 8 + 6) - level0(257 - 6));
    // The rows shape the cell: without a weight it is larger.
    const Cells unweighted = runAt(512, 0.0);
    const auto same = std::find(unweighted.provenance.begin(), unweighted.provenance.end(), anchors0[0]);
    ASSERT_NE(same, unweighted.provenance.end());
    EXPECT_LT(measurement(aloneCell, "area"),
              measurement(unweighted.objects[static_cast<size_t>(same - unweighted.provenance.begin())], "area"));
    for (const int32_t tile : {257, 65}) {
        const std::string label = std::to_string(tile) + "-pixel tiles";
        const Cells tiled = runAt(tile);
        ts::expectSameObjects(reference.objects, tiled.objects, label);
        EXPECT_EQ(tiled.provenance, reference.provenance) << label;
    }
}

TEST(ExpandCells, PropagationRestrictionAdmitsACellWhereItsNucleusIs) {
    // The discs of RestrictionAdmitsACellWhereItsNucleusIs, anchored at (60, 40)
    // and (120, 60). Outside them the plane holds 200 on odd columns and 0 on
    // even ones: at weight 0.01 a step along a column costs its length, so disc
    // 0's cell reaches the whole radius up, to row 30, and one to the next
    // column costs sqrt 5 or more.
    const Layout layout(160, 100, {disc(60, 50, 10), disc(120, 70, 10)});
    ts::AnchorSource raw = layout.raw();
    const ExpandCellsParameters parameters = propagationParameters(10, 40, 0.01);
    const Plane plane = [&layout](int64_t x, int64_t y) {
        return layout.shapeAt(x, y) >= 0 ? layout.pixel(x, y) : x % 2 != 0 ? 200.0 : 0.0;
    };
    const Cells whole = runOnPlane(layout, plane, parameters, {{"nuclei", &raw}}, 256);
    ASSERT_EQ(whole.objects.size(), 2u);
    ASSERT_EQ(whole.objects[0].geometry().boundingBox().y, 30);
    // The columns shape the cells: without a weight they are larger.
    const Cells unweighted = runOnPlane(layout, plane, propagationParameters(10, 40, 0.0), {{"nuclei", &raw}}, 256);
    ASSERT_EQ(unweighted.provenance, whole.provenance);
    for (size_t i = 0; i < whole.objects.size(); ++i) {
        EXPECT_LT(measurement(whole.objects[i], "area"), measurement(unweighted.objects[i], "area")) << "cell " << i;
    }
    const auto scene =
        ts::makeSyntheticScene({{layout.width(), layout.height(), 0, 0}}, {slideio::DataType::DT_Float32},
                               [plane](int, int64_t x, int64_t y) { return plane(x, y); });

    // The first ROI cuts disc 0's cell above its nucleus and holds both
    // anchors; the second holds that cell's top rows, not its anchor.
    const Rect64 rois[] = {{0, 35, 160, 65}, {0, 0, 160, 40}};
    for (const Rect64& roi : rois) {
        const bool holdsAnchors = roi.y == 35;
        const Point64 corners[] = {{roi.x, roi.y},
                                   {roi.x + roi.width, roi.y},
                                   {roi.x + roi.width, roi.y + roi.height},
                                   {roi.x, roi.y + roi.height}};
        Polygon polygon;
        polygon.addRing(corners, 4, false);
        for (const bool asPolygon : {false, true}) {
            PipelineSpec spec;
            spec.then(makeExpandCells(parameters));
            if (asPolygon) {
                spec.restrictToPolygon(polygon);
            } else {
                spec.restrictTo(roi);
            }
            for (const int32_t tile : {256, 32}) {
                const std::string label = "ROI at y = " + std::to_string(roi.y) +
                                          (asPolygon ? ", polygon" : ", rect") + ", " + std::to_string(tile) +
                                          "-pixel tiles";
                std::vector<int64_t> provenance;
                const std::vector<ObjectRecord> restricted =
                    ts::runWithRasters(scene, spec, tile, {{"nuclei", &raw}}, 4, &provenance);
                if (holdsAnchors) {
                    ts::expectSameObjects(whole.objects, restricted, label);
                    EXPECT_EQ(provenance, whole.provenance) << label;
                } else {
                    EXPECT_TRUE(restricted.empty()) << label << ": " << restricted.size() << " cells";
                }
            }
        }
    }
}
