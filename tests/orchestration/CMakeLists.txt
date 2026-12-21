add_executable(flexraw_orchestration_tests)

set_target_properties(flexraw_orchestration_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime"
)

target_sources(flexraw_orchestration_tests PRIVATE
    ../support/qt_core_test_main.cpp
    catalog_orchestrator_test.cpp
    catalog_session_orchestrator_test.cpp
    catalog_thumbnail_orchestrator_test.cpp
    client_error_projection_test.cpp
    compute_permit_pool_test.cpp
    editor_client_projection_test.cpp
    editor_orchestrator_test.cpp
    editor_local_mask_test.cpp
    local_mask_preview_test.cpp
    local_mask_raster_source_test.cpp
    raster_consistency_test.cpp
    local_mask_export_test.cpp
    export_orchestrator_test.cpp
    export_placement_test.cpp
    local_export_memory_test.cpp
    preview_orchestrator_test.cpp
    preset_orchestrator_test.cpp
    qt_source_resolution_event_source_test.cpp
    test_application.h
    worker_health_orchestrator_test.cpp
)

target_link_libraries(flexraw_orchestration_tests PRIVATE
    flexraw_core_orchestration
    flexraw_core_geometry_processing
    flexraw_core_preview
    flexraw_platform_api
    flexraw_test_support
    GTest::gtest
)

include(GoogleTest)

gtest_discover_tests(flexraw_orchestration_tests
    DISCOVERY_MODE PRE_TEST
    PROPERTIES
        ENVIRONMENT "QT_PLUGIN_PATH=${FLEXRAW_QT_PLUGIN_PATH}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${FLEXRAW_VCPKG_BIN_PATH}"
)
