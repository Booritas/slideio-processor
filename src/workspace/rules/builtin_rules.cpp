// Requirements: UR-CLS-1, UR-STG-14
#include <workspace/rules/builtin_rules.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

namespace slideio::processor::detail {

namespace {

// Leaves a rule the catalog already holds as it is, whoever registered it, one registered
// between the check and the registration included.
void registerOne(const char* name, ObjectRuleFactoryPtr (*makeFactory)()) {
    OperationCatalog& catalog = OperationCatalog::instance();
    if (catalog.isRule(name)) return;
    try {
        catalog.registerRuleFactory(makeFactory());
    } catch (const InvalidArgumentError&) {
        if (!catalog.isRule(name)) throw;
    }
}

// Registers the rules when the engine library is loaded. An exception escaping a static
// initialiser would terminate the process, so it is dropped, as for the operations
// (algorithm/registry.cpp).
struct LoadTimeRegistration {
    LoadTimeRegistration() noexcept {
        try {
            registerBuiltinRules();
        } catch (...) {
        }
    }
};

const LoadTimeRegistration loadTimeRegistration;

} // namespace

void registerBuiltinRules() {
    registerOne("object.threshold_classes", &makeThresholdClassesFactory);
    registerOne("object.score", &makeScoreFactory);
    registerOne("object.neighbours", &makeNeighboursFactory);
    registerOne("object.relate", &makeRelateFactory);
    registerOne("object.density", &makeDensityFactory);
    registerOne("object.overlap", &makeOverlapFactory);
}

} // namespace slideio::processor::detail
