// Requirements: UR-CLS-1, UR-STG-14, UR-SPA-1
#pragma once

// The built-in object rules and their registration with OperationCatalog. Not installed.

#include <slideio/processor/pipeline/object_rule.hpp>

namespace slideio::processor::detail {

// Registers every built-in rule the catalog does not hold yet; idempotent and safe to call from
// any thread. Called when the engine library is loaded. Throws InvalidArgumentError when the
// catalog refuses a factory for another reason than its name being a rule already.
void registerBuiltinRules();

// object.threshold_classes (threshold_classes.cpp).
ObjectRuleFactoryPtr makeThresholdClassesFactory();
// object.score (score.cpp).
ObjectRuleFactoryPtr makeScoreFactory();
// object.neighbours (neighbours.cpp).
ObjectRuleFactoryPtr makeNeighboursFactory();

} // namespace slideio::processor::detail
