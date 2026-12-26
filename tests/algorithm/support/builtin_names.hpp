// Requirements: UR-EXT-5, UR-ALG-9
#pragma once

#include <slideio/processor/pipeline/operation_catalog.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace slideio::processor::testing_support {

/// Whether @p name is in one of the families the built-in operations use.
inline bool isBuiltinName(const char* name) {
    return std::strncmp(name, "pixel.", 6) == 0 || std::strncmp(name, "segment.", 8) == 0 ||
           std::strncmp(name, "measure.", 8) == 0;
}

/// The names of the registered built-in operations, in catalog order.
inline std::vector<std::string> builtinNames() {
    std::vector<std::string> names;
    const OperationCatalog& catalog = OperationCatalog::instance();
    for (int32_t i = 0; i < catalog.count(); ++i) {
        if (isBuiltinName(catalog.nameAt(i))) {
            names.emplace_back(catalog.nameAt(i));
        }
    }
    return names;
}

} // namespace slideio::processor::testing_support
