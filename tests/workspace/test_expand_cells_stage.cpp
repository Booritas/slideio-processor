// Requirements: UR-SEG-12, UR-SEG-16, UR-SEG-17
// segment.expand_cells through the workspace: a stage grows cells from the nuclei a stage
// before it wrote, with a parent edge from each nucleus to its cell when the nuclei lie
// beneath the cells, a tissue layer as the limit, the same cells at any tile size.
#include "workspace/support/test_slide.hpp"

#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/stage_runner.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace slideio::processor;
using testing_support::TempDirectory;

namespace fs = std::filesystem;

namespace {

// The chain that finds the dark discs of a test slide: grey, dark pixels foreground,
// connected components.
PipelineSpec discChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 128.0).setString("direction", "Below"));
    spec.operation("segment.connected_components", OperationParameters());
    return spec;
}

// The white region of an edge slide as one object, its discs filled.
PipelineSpec tissueChain() {
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("pixel.threshold_fixed",
                   OperationParameters().setDouble("value", 230.0).setString("direction", "Above"));
    spec.operation("segment.connected_components", OperationParameters().setBool("extractHoles", false));
    return spec;
}

// Grey, then cells grown 10 px from the nuclei bound as "nuclei" into the layer `cells`
// named `cellsName`; the tissue layer bound as "tissue" stops them when it is valid. The
// weight, and the ceiling when not null, are given with Propagation growth only; a positive
// membrane width with plane 0, the grey, and the membrane threshold when not null.
StageDefinition cellStage(LayerId nuclei, LayerId cells, const char* cellsName = "cells", bool containsEdges = true,
                          LayerId tissue = LayerId(), CellGrowth growth = CellGrowth::Distance,
                          double intensityWeight = 0.0, const double* intensityCeiling = nullptr,
                          int32_t membraneWidthPx = 0, const double* membraneThreshold = nullptr) {
    const bool limited = tissue.isValid();
    ExpandCellsParameters parameters = ExpandCellsParameters()
                                           .nuclei("nuclei")
                                           .radiusPx(10)
                                           .maximumNucleusSizePx(120)
                                           .containsEdges(containsEdges)
                                           .targetLayer(cellsName);
    if (limited) parameters.limit("tissue");
    if (growth == CellGrowth::Propagation) {
        parameters.growth(growth).intensityWeight(intensityWeight);
        if (intensityCeiling != nullptr) parameters.intensityCeiling(*intensityCeiling);
    }
    if (membraneWidthPx > 0) {
        parameters.membraneWidthPx(membraneWidthPx).membranePlane(0);
        if (membraneThreshold != nullptr) parameters.membraneThreshold(*membraneThreshold);
    }
    PipelineSpec spec;
    spec.operation("pixel.colour_convert", OperationParameters().setString("from", "Rgb").setString("to", "Grey"));
    spec.operation("segment.expand_cells", makeExpandCells(parameters)->parameters());
    StageDefinition def("cells");
    def.readsLayerAsRaster("nuclei", nuclei, LayerRasterContent::ObjectAnchor);
    if (limited) def.readsLayerAsRaster("tissue", tissue, LayerRasterContent::Membership);
    def.writesLayer(cells).pipeline(spec);
    return def;
}

enum class SlideKind { Blobs, Edge };

// A 600 x 600 slide in a workspace whose layer "cells" lies under the pixel layer and
// "nuclei" under "cells", the layout a parent edge from a nucleus to its cell needs; and a
// tissue layer beside them.
struct Fixture {
    explicit Fixture(SlideKind kind = SlideKind::Blobs, const Configuration& config = Configuration::defaults()) {
        fs::create_directories(dir.path());
        const fs::path file = dir.path() / "slide.tif";
        const fs::path slide = kind == SlideKind::Blobs ? testing_support::writeBlobSlide(file, 600, 600)
                                                        : testing_support::writeEdgeBlobSlide(file, 600, 600);
        workspace = Workspace::create((dir.path() / "ws").u8string().c_str(), slide.u8string().c_str(), 0, config);
        LayerLifecycle& life = workspace->layerLifecycle();
        cells = life.declareSemantic("cells", workspace->layers().pixelLayer());
        nuclei = life.declareSemantic("nuclei", cells);
        tissue = life.declareSemantic("tissue", workspace->layers().pixelLayer());
        StageDefinition nucleiDef("nuclei");
        nucleiDef.writesLayer(nuclei).pipeline(discChain());
        nucleiStage = stages().declare(nucleiDef);
    }
    ~Fixture() {
        if (workspace) workspace->close();
    }

    StageRegistry& stages() { return workspace->stages(); }
    Store& store() { return *workspace->store(); }
    int64_t objectsOf(LayerId layer) { return store().objects().count(ObjectQuery().layer(layer)); }

    // The objects of a layer, by anchor.
    std::vector<ObjectRecord> recordsOf(LayerId layer) {
        std::vector<ObjectRecord> records;
        const CursorPtr cursor = store().objects().query(ObjectQuery().layer(layer));
        while (cursor->next()) records.push_back(cursor->current());
        std::sort(records.begin(), records.end(), [](const ObjectRecord& a, const ObjectRecord& b) {
            return a.id().anchorPacked() < b.id().anchorPacked();
        });
        return records;
    }

    TempDirectory dir;
    WorkspacePtr workspace;
    LayerId cells, nuclei, tissue;
    StageId nucleiStage;
};

double measurementOf(const ObjectRecord& record, const char* name) {
    Measurement m;
    EXPECT_TRUE(record.measurements().find(name, m)) << name;
    return m.value();
}

std::vector<Point64> ringOf(const Polygon& polygon, int32_t ring) {
    std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
    polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
    return points;
}

// What differs between two layers' objects, in anchor order: anchors, rings point for
// point, measurements bit for bit. Empty when nothing does.
std::string differenceOf(const std::vector<ObjectRecord>& want, const std::vector<ObjectRecord>& got) {
    std::ostringstream out;
    out.precision(17);
    if (got.size() != want.size()) {
        out << got.size() << " objects, " << want.size() << " expected";
        return out.str();
    }
    for (size_t i = 0; i < want.size() && out.tellp() == 0; ++i) {
        const Polygon& a = want[i].geometry();
        const Polygon& b = got[i].geometry();
        if (got[i].id().anchorPacked() != want[i].id().anchorPacked()) {
            out << "object " << i << ": a different anchor";
            continue;
        }
        bool same = a.ringCount() == b.ringCount();
        for (int32_t r = 0; same && r < a.ringCount(); ++r) {
            same = a.ringIsHole(r) == b.ringIsHole(r) && ringOf(a, r) == ringOf(b, r);
        }
        if (!same) {
            out << "object " << i << ": a different geometry";
            continue;
        }
        const MeasurementSet& wantSet = want[i].measurements();
        if (got[i].measurements().count() != wantSet.count()) {
            out << "object " << i << ": " << got[i].measurements().count() << " measurements, " << wantSet.count()
                << " expected";
            continue;
        }
        for (int32_t k = 0; k < wantSet.count(); ++k) {
            const Measurement m = wantSet.at(k);
            Measurement found;
            if (!got[i].measurements().find(m.name(), found) || found.value() != m.value()) {
                out << "object " << i << ": " << m.name() << " differs";
                break;
            }
        }
    }
    return out.str();
}

} // namespace

TEST(ExpandCellsStage, CellsCarryParentEdgesFromTheirNuclei) {
    Fixture f;
    StageRunner(*f.workspace, f.nucleiStage).run();
    ASSERT_EQ(f.objectsOf(f.nuclei), 9);

    const StageId cellStage = f.stages().declare(::cellStage(f.nuclei, f.cells));
    StageRunner runner(*f.workspace, cellStage);
    runner.run();
    EXPECT_EQ(f.stages().status(cellStage), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(f.cells), 9);
    EXPECT_EQ(runner.objectsWritten(), 9);
    EXPECT_EQ(runner.edgesAsserted(), 9);
    EXPECT_EQ(runner.derivedEdges(), 0);
    EXPECT_EQ(f.store().edges().parentEdgeCount(), 9);
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), 0);

    // Each nucleus's parent is a cell of its own, which holds the nucleus.
    const std::vector<ObjectRecord> cells = f.recordsOf(f.cells);
    std::set<int64_t> parents;
    for (const ObjectRecord& nucleus : f.recordsOf(f.nuclei)) {
        ObjectId parent;
        ASSERT_TRUE(f.store().edges().parentOf(nucleus.id(), parent)) << nucleus.id().anchorPacked();
        EXPECT_EQ(parent.layer(), f.cells);
        const auto cell = std::find_if(cells.begin(), cells.end(), [parent](const ObjectRecord& c) {
            return c.id().anchorPacked() == parent.anchorPacked();
        });
        ASSERT_NE(cell, cells.end()) << "the parent of " << nucleus.id().anchorPacked() << " is no cell";
        parents.insert(parent.anchorPacked());
        // Each disc of radius 20, grown by 10: a disc of radius 30 in a box 61 px across.
        const Rect64 nucleusBox = nucleus.boundingBox();
        const Rect64 cellBox = cell->boundingBox();
        EXPECT_EQ(cellBox.x, nucleusBox.x - 10);
        EXPECT_EQ(cellBox.y, nucleusBox.y - 10);
        EXPECT_EQ(cellBox.width, nucleusBox.width + 20);
        EXPECT_EQ(cellBox.height, nucleusBox.height + 20);
        EXPECT_EQ(measurementOf(*cell, "nucleus.area"), measurementOf(nucleus, "area"));
        EXPECT_GT(measurementOf(*cell, "cytoplasm.area"), 0.0);
    }
    EXPECT_EQ(parents.size(), 9u);
}

TEST(ExpandCellsStage, ContainsEdgesOffGrowsCellsWithoutEdges) {
    Fixture f;
    // Nuclei beside cells, both under the pixel layer: no parent edge is possible.
    LayerLifecycle& life = f.workspace->layerLifecycle();
    const LayerId cells = life.declareSemantic("flat_cells", f.workspace->layers().pixelLayer());
    const LayerId nuclei = life.declareSemantic("flat_nuclei", f.workspace->layers().pixelLayer());
    StageDefinition nucleiDef("flat_nuclei");
    nucleiDef.writesLayer(nuclei).pipeline(discChain());
    StageRunner(*f.workspace, f.stages().declare(nucleiDef)).run();
    ASSERT_EQ(f.objectsOf(nuclei), 9);

    const StageId cellStage = f.stages().declare(::cellStage(nuclei, cells, "flat_cells", false));
    StageRunner runner(*f.workspace, cellStage);
    runner.run();
    EXPECT_EQ(f.stages().status(cellStage), StageStatus::Complete);
    EXPECT_EQ(f.objectsOf(cells), 9);
    EXPECT_EQ(runner.edgesAsserted(), 0);
    EXPECT_EQ(f.store().edges().parentEdgeCount(), 0);
    EXPECT_EQ(f.store().edges().derivedFromEdgeCount(), 0);
}

TEST(ExpandCellsStage, LimitFromATissueLayer) {
    // The edge slide: tissue is its white region, x < kEdgeX. Disc A lies inside it, 5 px
    // from the edge, so its cell would cross it; disc B lies wholly outside; disc C deep
    // inside; disc D across the edge.
    Fixture f(SlideKind::Edge);
    StageRunner(*f.workspace, f.nucleiStage).run();
    ASSERT_EQ(f.objectsOf(f.nuclei), 4);
    StageDefinition tissueDef("tissue");
    tissueDef.writesLayer(f.tissue).pipeline(tissueChain());
    StageRunner(*f.workspace, f.stages().declare(tissueDef)).run();
    const std::vector<ObjectRecord> tissue = f.recordsOf(f.tissue);
    ASSERT_EQ(tissue.size(), 1u);
    ASSERT_EQ(tissue[0].boundingBox().x + tissue[0].boundingBox().width, testing_support::kEdgeX);

    const StageId cellStage = f.stages().declare(::cellStage(f.nuclei, f.cells, "cells", true, f.tissue));
    StageRunner(*f.workspace, cellStage).run();
    ASSERT_EQ(f.stages().status(cellStage), StageStatus::Complete);
    const std::vector<ObjectRecord> nuclei = f.recordsOf(f.nuclei);
    const std::vector<ObjectRecord> cells = f.recordsOf(f.cells);
    ASSERT_EQ(cells.size(), 4u);

    // No cell holds a pixel outside the tissue but its nucleus's.
    for (const ObjectRecord& cell : cells) {
        const Rect64 box = cell.boundingBox();
        for (int64_t y = box.y; y < box.y + box.height; ++y) {
            for (int64_t x = box.x; x < box.x + box.width; ++x) {
                const Point64 pixel{x, y};
                if (!cell.geometry().contains(pixel) || tissue[0].geometry().contains(pixel)) continue;
                const bool nucleusPixel = std::any_of(nuclei.begin(), nuclei.end(), [pixel](const ObjectRecord& n) {
                    return n.geometry().contains(pixel);
                });
                EXPECT_TRUE(nucleusPixel) << "cell " << cell.id().anchorPacked() << " holds (" << x << ", " << y
                                          << "), outside the tissue";
            }
        }
    }
    // Each cell by its nucleus.
    for (const ObjectRecord& nucleus : nuclei) {
        ObjectId parent;
        ASSERT_TRUE(f.store().edges().parentOf(nucleus.id(), parent));
        const auto cell = std::find_if(cells.begin(), cells.end(), [parent](const ObjectRecord& c) {
            return c.id().anchorPacked() == parent.anchorPacked();
        });
        ASSERT_NE(cell, cells.end());
        const Rect64 n = nucleus.boundingBox();
        const Rect64 c = cell->boundingBox();
        const int64_t centreX = n.x + n.width / 2;
        if (centreX == testing_support::kEdgeX - 25) {
            // A: stopped at the edge, 5 px out rather than 10.
            EXPECT_EQ(c.x + c.width, testing_support::kEdgeX) << "disc A's cell";
            EXPECT_EQ(c.x, n.x - 10) << "disc A's cell grows freely inside";
        } else if (centreX == testing_support::kEdgeX + 60) {
            // B: outside the tissue, its cell is its nucleus.
            EXPECT_EQ(measurementOf(*cell, "cytoplasm.area"), 0.0) << "disc B's cell";
            EXPECT_EQ(measurementOf(*cell, "nucleus.fraction"), 1.0) << "disc B's cell";
        } else if (centreX == testing_support::kEdgeX + 3) {
            // D: grows on the tissue side only.
            EXPECT_EQ(c.x, n.x - 10) << "disc D's cell";
            EXPECT_EQ(c.x + c.width, n.x + n.width) << "disc D's cell";
        } else {
            // C: deep inside, grown all round.
            EXPECT_EQ(centreX, 100);
            EXPECT_EQ(c.width, n.width + 20) << "disc C's cell";
        }
    }
}

TEST(ExpandCellsStage, StageIsExactAcrossConfigurations) {
    std::vector<ObjectRecord> cellsAt[2];
    const int32_t tileSizes[] = {100, 256};
    for (int i = 0; i < 2; ++i) {
        const Configuration config = ConfigurationBuilder(Configuration::defaults())
                                         .tileSize(tileSizes[i], tileSizes[i])
                                         .tileSizeFromSlide(false)
                                         .build();
        Fixture f(SlideKind::Edge, config);
        StageRunner(*f.workspace, f.nucleiStage).run();
        StageDefinition tissueDef("tissue");
        tissueDef.writesLayer(f.tissue).pipeline(tissueChain());
        StageRunner(*f.workspace, f.stages().declare(tissueDef)).run();
        const StageId cellStage = f.stages().declare(::cellStage(f.nuclei, f.cells, "cells", true, f.tissue));
        StageRunner(*f.workspace, cellStage).run();
        ASSERT_EQ(f.stages().status(cellStage), StageStatus::Complete) << tileSizes[i];
        cellsAt[i] = f.recordsOf(f.cells);
        ASSERT_EQ(cellsAt[i].size(), 4u) << tileSizes[i];
    }
    const std::string difference = differenceOf(cellsAt[1], cellsAt[0]);
    EXPECT_TRUE(difference.empty()) << "100-px tiles against 256-px tiles: " << difference;
}

TEST(ExpandCellsStage, PropagationWithALimitFromATissueLayer) {
    // The edge slide of LimitFromATissueLayer. The discs are 235 grey levels
    // darker than the tissue, but the step off a nucleus costs its length, and
    // the tissue is flat, so the weight does not act and a cell grows the whole
    // radius, 10 px, as with Distance growth: the area check tells the two apart.
    // Disc C's cell, clear of the edge: the pixels within an octagonal distance
    // of 10 of a disc of radius 20, fewer than Distance growth gives it.
    int64_t octagon = 0;
    int64_t euclidean = 0;
    for (int64_t y = -30; y <= 30; ++y) {
        for (int64_t x = -30; x <= 30; ++x) {
            bool inOctagon = false;
            bool inRound = false;
            for (int64_t sy = -20; sy <= 20; ++sy) {
                for (int64_t sx = -20; sx <= 20; ++sx) {
                    if (sx * sx + sy * sy > 20 * 20) continue;
                    const int64_t dx = std::abs(x - sx);
                    const int64_t dy = std::abs(y - sy);
                    const double length = static_cast<double>(std::max(dx, dy)) +
                                          (std::sqrt(2.0) - 1.0) * static_cast<double>(std::min(dx, dy));
                    inOctagon = inOctagon || length <= 10.0;
                    inRound = inRound || dx * dx + dy * dy <= 10 * 10;
                }
            }
            octagon += inOctagon ? 1 : 0;
            euclidean += inRound ? 1 : 0;
        }
    }
    ASSERT_LT(octagon, euclidean);
    // The last run has an intensity ceiling, 100, below the tissue's grey level; on a
    // flat tissue it changes no cell.
    const double ceiling = 100.0;
    std::vector<ObjectRecord> cellsAt[3];
    const int32_t tileSizes[] = {100, 256, 256};
    for (int i = 0; i < 3; ++i) {
        const std::string label = std::to_string(tileSizes[i]) + "-px tiles" + (i == 2 ? ", with a ceiling" : "");
        const Configuration config = ConfigurationBuilder(Configuration::defaults())
                                         .tileSize(tileSizes[i], tileSizes[i])
                                         .tileSizeFromSlide(false)
                                         .build();
        Fixture f(SlideKind::Edge, config);
        StageRunner(*f.workspace, f.nucleiStage).run();
        StageDefinition tissueDef("tissue");
        tissueDef.writesLayer(f.tissue).pipeline(tissueChain());
        StageRunner(*f.workspace, f.stages().declare(tissueDef)).run();
        const StageId cellStage = f.stages().declare(
            ::cellStage(f.nuclei, f.cells, "cells", true, f.tissue, CellGrowth::Propagation, 0.01,
                        i == 2 ? &ceiling : nullptr));
        // The stage records the ceiling by name, and only when it was set.
        const PipelineSpec& recorded = f.stages().definition(cellStage).pipeline();
        ASSERT_EQ(recorded.operationCount(), 2) << label;
        double value = 0.0;
        EXPECT_EQ(recorded.operationParameters(1).getDouble("intensityCeiling", value), i == 2) << label;
        EXPECT_EQ(value, i == 2 ? ceiling : 0.0) << label;
        StageRunner(*f.workspace, cellStage).run();
        ASSERT_EQ(f.stages().status(cellStage), StageStatus::Complete) << label;
        cellsAt[i] = f.recordsOf(f.cells);
        ASSERT_EQ(cellsAt[i].size(), 4u) << label;

        // Each cell by its nucleus.
        for (const ObjectRecord& nucleus : f.recordsOf(f.nuclei)) {
            ObjectId parent;
            ASSERT_TRUE(f.store().edges().parentOf(nucleus.id(), parent)) << label;
            const auto cell = std::find_if(cellsAt[i].begin(), cellsAt[i].end(), [parent](const ObjectRecord& c) {
                return c.id().anchorPacked() == parent.anchorPacked();
            });
            ASSERT_NE(cell, cellsAt[i].end()) << label;
            const Rect64 n = nucleus.boundingBox();
            const Rect64 c = cell->boundingBox();
            const int64_t centreX = n.x + n.width / 2;
            if (centreX == testing_support::kEdgeX - 25) {
                EXPECT_EQ(c.x + c.width, testing_support::kEdgeX) << label << ", disc A's cell stops at the edge";
                EXPECT_EQ(c.x, n.x - 10) << label << ", disc A's cell";
            } else if (centreX == testing_support::kEdgeX + 60) {
                EXPECT_EQ(measurementOf(*cell, "cytoplasm.area"), 0.0) << label << ", disc B's cell";
            } else if (centreX == testing_support::kEdgeX + 3) {
                EXPECT_EQ(c.x, n.x - 10) << label << ", disc D's cell";
                EXPECT_EQ(c.x + c.width, n.x + n.width) << label << ", disc D's cell";
            } else {
                EXPECT_EQ(centreX, 100) << label;
                EXPECT_EQ(c.width, n.width + 20) << label << ", disc C's cell";
                EXPECT_EQ(measurementOf(*cell, "area"), static_cast<double>(octagon)) << label << ", disc C's cell";
            }
        }
    }
    const std::string difference = differenceOf(cellsAt[1], cellsAt[0]);
    EXPECT_TRUE(difference.empty()) << "100-px tiles against 256-px tiles: " << difference;
    const std::string ceilingDifference = differenceOf(cellsAt[1], cellsAt[2]);
    EXPECT_TRUE(ceilingDifference.empty()) << "with a ceiling against without: " << ceilingDifference;
}

TEST(ExpandCellsStage, MembraneThroughAWorkspace) {
    // The nine discs, dark on white, so every cell's membrane is white, above the
    // threshold, all round. The last run has no membrane.
    const double threshold = 100.0;
    std::vector<ObjectRecord> cellsAt[3];
    const int32_t tileSizes[] = {100, 256, 256};
    for (int i = 0; i < 3; ++i) {
        const bool membrane = i < 2;
        const std::string label = std::to_string(tileSizes[i]) + "-px tiles" + (membrane ? "" : ", no membrane");
        const Configuration config = ConfigurationBuilder(Configuration::defaults())
                                         .tileSize(tileSizes[i], tileSizes[i])
                                         .tileSizeFromSlide(false)
                                         .build();
        Fixture f(SlideKind::Blobs, config);
        StageRunner(*f.workspace, f.nucleiStage).run();
        const StageId cellStage = f.stages().declare(
            ::cellStage(f.nuclei, f.cells, "cells", true, LayerId(), CellGrowth::Distance, 0.0, nullptr,
                        membrane ? 2 : 0, membrane ? &threshold : nullptr));
        // The declared stage carries the three keys, and only when they were set.
        const PipelineSpec& recorded = f.stages().definition(cellStage).pipeline();
        ASSERT_EQ(recorded.operationCount(), 2) << label;
        const OperationParameters& parameters = recorded.operationParameters(1);
        int64_t width = -1;
        int64_t plane = -1;
        double value = -1.0;
        EXPECT_EQ(parameters.getInt("membraneWidthPx", width), membrane) << label;
        EXPECT_EQ(parameters.getInt("membranePlane", plane), membrane) << label;
        EXPECT_EQ(parameters.getDouble("membraneThreshold", value), membrane) << label;
        if (membrane) {
            EXPECT_EQ(width, 2) << label;
            EXPECT_EQ(plane, 0) << label;
            EXPECT_EQ(value, threshold) << label;
        }
        StageRunner(*f.workspace, cellStage).run();
        ASSERT_EQ(f.stages().status(cellStage), StageStatus::Complete) << label;
        cellsAt[i] = f.recordsOf(f.cells);
        ASSERT_EQ(cellsAt[i].size(), 9u) << label;
        for (const ObjectRecord& cell : cellsAt[i]) {
            if (membrane) {
                EXPECT_GT(measurementOf(cell, "membrane.area"), 0.0) << label;
                EXPECT_EQ(measurementOf(cell, "membrane.completeness"), 1.0) << label;
            } else {
                Measurement m;
                EXPECT_FALSE(cell.measurements().find("membrane.area", m)) << label;
                EXPECT_FALSE(cell.measurements().find("membrane.completeness", m)) << label;
            }
        }
    }
    const std::string difference = differenceOf(cellsAt[1], cellsAt[0]);
    EXPECT_TRUE(difference.empty()) << "100-px tiles against 256-px tiles: " << difference;
}
