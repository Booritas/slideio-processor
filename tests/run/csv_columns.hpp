// Requirements: UR-SEG-6
// Test-only: the calibrated "area.um2" column of an exported CSV against the pixel areas the store holds.
#pragma once

#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace slideio::processor::testing_support {

inline std::vector<std::string> splitCsvLine(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream in(line);
    std::string cell;
    while (std::getline(in, cell, ',')) cells.push_back(cell);
    return cells;
}

// The calibrated "area.um2" column of a CSV, sorted; the "#" provenance lines are skipped.
inline std::vector<double> csvAreaColumn(const std::filesystem::path& file) {
    std::ifstream in(file);
    std::string line;
    bool haveHeader = false;
    size_t column = 0;
    std::vector<double> values;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::string> cells = splitCsvLine(line);
        if (!haveHeader) {
            const auto found = std::find(cells.begin(), cells.end(), "area.um2");
            EXPECT_NE(found, cells.end()) << "no area.um2 column";
            if (found == cells.end()) return values;
            column = static_cast<size_t>(found - cells.begin());
            haveHeader = true;
            continue;
        }
        values.push_back(std::stod(cells.at(column)));
    }
    std::sort(values.begin(), values.end());
    return values;
}

// The pixel "area" of every object of a layer, sorted.
inline std::vector<double> storedPixelAreas(Workspace& ws, const char* layerName) {
    LayerId layer;
    EXPECT_TRUE(ws.layers().find(layerName, layer)) << layerName;
    std::vector<double> values;
    const CursorPtr cursor = ws.store()->objects().query(ObjectQuery().layer(layer));
    while (cursor->next()) {
        Measurement area;
        EXPECT_TRUE(cursor->current().measurements().find("area", area));
        values.push_back(area.value());
    }
    std::sort(values.begin(), values.end());
    return values;
}

// The CSV's area.um2 column is the stored pixel area times `areaScale` (um2 per pixel).
inline void expectCsvAreasScaled(const std::filesystem::path& csv, Workspace& ws, const char* layerName,
                                 double areaScale) {
    const std::vector<double> written = csvAreaColumn(csv);
    const std::vector<double> pixels = storedPixelAreas(ws, layerName);
    ASSERT_FALSE(pixels.empty());
    ASSERT_EQ(written.size(), pixels.size());
    for (size_t i = 0; i < pixels.size(); ++i) {
        EXPECT_NEAR(written[i], pixels[i] * areaScale, 1e-9 * pixels[i] * areaScale + 1e-12);
    }
}

} // namespace slideio::processor::testing_support
