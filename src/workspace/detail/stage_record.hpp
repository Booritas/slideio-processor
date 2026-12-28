// Requirements: UR-STG-4, UR-STG-13, UR-STG-14, UR-RES-11, UR-RES-20, UR-SEG-11
#pragma once

// The durable record of a stage definition (SDS 04 4.2), shared by the stage registry
// that stores it and the code that compares declarations. Not installed. Exported from the
// engine only with test seams on (SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS): the registry calls
// them inside the engine, and tests reach them through the export.

#include <pipeline/detail/engine_test_export.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/raster_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>

#include <cstdint>
#include <string>

namespace slideio::processor::detail {

// Reads of a definition's members the public accessors do not give: the explicit
// readsLayer calls, apart from the reads the other declarations imply, and whether
// selectsObjects() was called, with or without a rule.
struct StageDefinitionAccess {
    static int32_t explicitReadCount(const StageDefinition& definition) noexcept;
    static LayerId explicitReadAt(const StageDefinition& definition, int32_t index);
    static bool hasSelection(const StageDefinition& definition) noexcept;
};

// The record, stageRecordVersion 1 (2 for an import stage and 3 for an object stage, below),
// naming every layer, raster, stage and label through the store's registries. A layer raster
// whose query filters more than its layer carries a "query" object right after its "content":
// "stage" and "label" by name,
// "labelFilter" and "attachment" when not Any, "intersecting" as [x, y, w, h], "within" as
// {"predicate", "rings"} with rings as {"hole", "points"}, and "atLeast" and "atMost" as arrays
// of {"name", "value"} in the order the query holds them (an array, so a name repeated with one
// direction keeps every bound). A plain binding has no "query", so such records are unchanged.
// An import stage, and only one, is written as stageRecordVersion 2: its "pipeline" is null and
// "import" follows it, {"kind", "path", "policy", "labelValues"}, with labelValues an object
// from the decimal pixel value to its label in ascending numeric order. The import form is
// exclusive with a pipeline, which StageRegistry::declare() checks; the record does not hold one.
// An object stage, and only one, is written as stageRecordVersion 3: its "pipeline" is null, and
// "selectsObjects" and "objectRule" follow it. "selectsObjects" is {"layer", "query"}, the layer
// by name and the "query" of a layer raster, absent for the whole layer; "objectRule" is {"name",
// "parameters"}, with the parameters as OperationParameters::toJson() writes them.
// Throws InvalidArgumentError naming the stage when an id is unknown to the store, or when a
// stage with an object rule selects no objects.
SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS std::string stageRecordJson(const StageDefinition& definition,
                                                                   const Store& store);

// The inverse. Throws InvalidArgumentError on text that does not parse, a missing or
// mistyped member, a stageRecordVersion other than 1, 2 or 3, a version 2 record without a
// well-formed "import" or a version 3 record without a well-formed "selectsObjects" and
// "objectRule" (the message names the member), or a layer, raster, stage or label the
// store does not hold (the message names it). A "query" with every key absent is the plain
// binding.
SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS StageDefinition stageFromRecord(const char* json, const Store& store);

// Checks the JSON of a version 2 record's "import" as stageFromRecord() reads it, without a
// store. Throws InvalidArgumentError as it does.
void checkImportJson(const char* json);

// Gives `definition` the rule and parameters of the JSON of a version 3 record's "objectRule",
// read as stageFromRecord() reads it, without a store. Throws InvalidArgumentError as it does.
void objectRuleFromJson(const char* json, StageDefinition& definition);

// A deterministic text of every filter of a query except its layer: stage, label, label
// filter, attachment, rectangle, polygon (rings, hole flags, vertices) and predicate, and the
// measurement bounds sorted by (name, lower or upper, value). Equal texts mean the same
// selection within a layer; an unfiltered query gives the empty string.
SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS std::string canonicalQueryText(const ObjectQuery& query);

// True when the two declare the same stage: name, pipeline (PipelineSpec::equals), import,
// object rule (selection by canonicalQueryText, rule name, parameters by value) and every
// declaration list and optional, each list compared without regard to order.
SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS bool sameDeclaration(const StageDefinition& a, const StageDefinition& b);

} // namespace slideio::processor::detail
