add_library(slideio-processor-workspace OBJECT
    layer_lifecycle.cpp
    coarse_to_fine.cpp
    stage_registry.cpp
    staleness_graph.cpp
    detail/rule_context.cpp
    detail/staleness_edges.cpp
    detail/stage_reads.cpp
    stage_definition.cpp
    detail/stage_record.cpp
    stage_runner.cpp
    workspace.cpp
)
set_target_properties(slideio-processor-workspace PROPERTIES POSITION_INDEPENDENT_CODE ON)
# The sources are compiled here, so the export switch is defined here.
target_compile_definitions(slideio-processor-workspace PRIVATE SLIDEIO_PROCESSOR_ENGINE_API)
# The workspace depends on core, config, storage, pipeline and, for the raster source of a
# label-mask import, the masks module's public header, all resolved in the engine; it never links
# algorithm, whose operations it resolves by name through OperationCatalog.
target_link_libraries(slideio-processor-workspace
    PUBLIC slideio-processor-data slideio::slideio
    PRIVATE rapidjson)
target_include_directories(slideio-processor-workspace
    PUBLIC ${PROJECT_SOURCE_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
