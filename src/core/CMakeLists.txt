add_library(slideio-processor-core OBJECT
    block_view.cpp
    channel_selection.cpp
    control.cpp
    data_type.cpp
    error.cpp
    filtered_object_source.cpp
    geojson_reader.cpp
    geojson_writer.cpp
    geometry.cpp
    ids.cpp
    measurement.cpp
    flow.cpp
    layer_sources.cpp
    object_query.cpp
    log.cpp
    memory_budget.cpp
    object_record.cpp
    provenance.cpp
    raster_mask.cpp
    detail/coverage.cpp
    detail/level_mapping.cpp
    version.cpp
)
set_target_properties(slideio-processor-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(slideio-processor-core PRIVATE SLIDEIO_PROCESSOR_DATA_API)
target_include_directories(slideio-processor-core
    PUBLIC ${PROJECT_SOURCE_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(slideio-processor-core PRIVATE rapidjson)

set_source_files_properties(version.cpp PROPERTIES COMPILE_DEFINITIONS
    "SLIDEIO_PROCESSOR_VERSION_MAJOR=${PROJECT_VERSION_MAJOR};SLIDEIO_PROCESSOR_VERSION_MINOR=${PROJECT_VERSION_MINOR};SLIDEIO_PROCESSOR_VERSION_PATCH=${PROJECT_VERSION_PATCH};SLIDEIO_PROCESSOR_VERSION_STRING=\"${PROJECT_VERSION}\"")
