// Requirements: UR-SEG-12, UR-QA-2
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
    EXPECT_EQ(plain->workingSetBytesPerLevelPixel(), 48);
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
}
