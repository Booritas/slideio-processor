add_library(slideio-processor-reporting OBJECT
    export_result.cpp
    materialise.cpp
    column_schema.cpp
    csv_writer.cpp
    geojson_exporter.cpp
    detail/export_driver.cpp
    detail/columns.cpp
    detail/csv_format.cpp
    detail/wkt.cpp
    raster_tiff_writer.cpp
    label_mask.cpp
    scores.cpp
)
set_target_properties(slideio-processor-reporting PROPERTIES POSITION_INDEPENDENT_CODE ON)
# rapidjson (header-only) writes ScoreSummary::toJson.
target_link_libraries(slideio-processor-reporting PRIVATE rapidjson)
target_compile_definitions(slideio-processor-reporting PRIVATE SLIDEIO_PROCESSOR_DATA_API)
# Reporting reads through core, config and storage headers only: never pipeline,
# algorithm, workspace or OpenCV.
target_include_directories(slideio-processor-reporting
    PUBLIC ${PROJECT_SOURCE_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
