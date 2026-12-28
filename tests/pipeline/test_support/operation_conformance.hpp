// Requirements: UR-EXT-1, UR-EXT-5, UR-ALG-4, UR-ALG-9, UR-STG-4, UR-SEG-11
#pragma once

// The conformance test SDS 05 5.1 calls for, reusable by any library that
// registers operations (`algorithm` runs it for every built-in).

#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <string>

namespace slideio::processor::testing_support {

/// For the operation registered under @p name: creates it from @p parameters
/// (default OperationParameters unless the operation has a parameter without
/// a usable default), expects the parameter-independent declarations (name,
/// arity, supportedTypes, producesObjects) to equal the catalog's, then
/// round-trips create(name(), parameters()) and expects the same declarations
/// (halo and the other parameter-dependent ones included) and equal parameters.
/// Reports through gtest expectations.
void expectConformant(const char* name, const OperationParameters& parameters = OperationParameters());

/// For @p json, an OperationCatalog::describe() object: expects its
/// `parameters` member to be a JSON Schema of an object that has one typed
/// property per parameter the catalog declares for the operation or object rule, requires only
/// declared names and allows no other property.
/// Reports through gtest expectations.
void expectDescribedParametersSchema(const std::string& json);

} // namespace slideio::processor::testing_support
