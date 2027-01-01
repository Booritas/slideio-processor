add_library(slideio-processor-workspace OBJECT
    layer_lifecycle.cpp
    coarse_to_fine.cpp
    stage_registry.cpp
    staleness_graph.cpp
    detail/classifier_check.cpp
    detail/rule_context.cpp
    detail/staleness_edges.cpp
    detail/stage_reads.cpp
    stage_definition.cpp
    detail/stage_record.cpp
    rules/builtin_rules.cpp
    rules/threshold_classes.cpp
    rules/score.cpp
    rules/neighbours.cpp
    rules/relate.cpp
    rules/density.cpp
    rules/overlap.cpp
    rules/detail/other_layer.cpp
    rules/detail/polygon_distance.cpp
    rules/detail/region_index.cpp
    rules/detail/pixel_runs.cpp
    rules/detail/pixels_cache.cpp
    stage_runner.cpp
    workspace.cpp
)
set_target_properties(slideio-processor-workspace PROPERTIES POSITION_INDEPENDENT_CODE ON)
# The sources are compiled here, so the export switch is defined here.
target_compile_definitions(slideio-processor-workspace PRIVATE SLIDEIO_PROCESSOR_ENGINE_API)
# The workspace depends on core, config, storage, pipeline, reporting (the score summary) and, for
# the raster source of a label-mask import, the masks module's public header, all resolved in the
# engine or the data library it links; it never links algorithm, whose operations it resolves by
# name through OperationCatalog. The object rules read their parameters with algorithm's internal
# detail::BagReader, and object.neighbours and object.relate use its detail::centroidOf, both
# resolved in the engine too. BagReader's header includes others from src/algorithm, which only the
# rules' sources have on their path.
target_link_libraries(slideio-processor-workspace
    PUBLIC slideio-processor-data slideio::slideio
    PRIVATE rapidjson)
target_include_directories(slideio-processor-workspace
    PUBLIC ${PROJECT_SOURCE_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
set_source_files_properties(rules/threshold_classes.cpp rules/score.cpp rules/neighbours.cpp rules/relate.cpp
    rules/density.cpp rules/overlap.cpp PROPERTIES
    INCLUDE_DIRECTORIES ${PROJECT_SOURCE_DIR}/src/algorithm)
