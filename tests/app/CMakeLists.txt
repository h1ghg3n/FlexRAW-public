add_executable(flexraw_app_tests)

set_target_properties(flexraw_app_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime"
)

target_sources(flexraw_app_tests PRIVATE
    ../support/qt_core_test_main.cpp
    desktop_launch_options_test.cpp
    managed_catalog_session_test.cpp
    product_runtime_test.cpp
    runtime_resource_settings_test.cpp
    runtime_preview_resources_test.cpp
    runtime_local_export_resources_test.cpp
    runtime_shared_compute_test.cpp
)

target_link_libraries(flexraw_app_tests PRIVATE
    flexraw_app
    flexraw_core_orchestration
    flexraw_product_runtime
    GTest::gtest
)

include(GoogleTest)

gtest_discover_tests(flexraw_app_tests
    DISCOVERY_MODE PRE_TEST
    PROPERTIES
        ENVIRONMENT "QT_PLUGIN_PATH=${FLEXRAW_QT_PLUGIN_PATH}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${FLEXRAW_VCPKG_BIN_PATH}"
)

add_executable(flexraw_desktop_composition_tests)

set_target_properties(flexraw_desktop_composition_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime"
)

target_sources(flexraw_desktop_composition_tests PRIVATE
    ../ui/ui_test_main.cpp
    desktop_composition_test.cpp
)

target_link_libraries(flexraw_desktop_composition_tests PRIVATE
    flexraw_app
    flexraw_core_orchestration
    flexraw_product_runtime
    GTest::gtest
    Qt6::Widgets
)

target_compile_definitions(flexraw_desktop_composition_tests PRIVATE
    FLEXRAW_UI_TEST_QT_PLUGIN_PATH="${FLEXRAW_QT_PLUGIN_PATH}"
    FLEXRAW_UI_TEST_TEMP_PATH="${CMAKE_CURRENT_BINARY_DIR}/desktop-temp"
)

# Static Qt on Linux links only the default platform plugin; ui_test_main selects "minimal".
if(NOT WIN32 AND TARGET Qt6::QMinimalIntegrationPlugin)
    qt_import_plugins(flexraw_desktop_composition_tests INCLUDE Qt6::QMinimalIntegrationPlugin)
endif()
gtest_discover_tests(flexraw_desktop_composition_tests
    DISCOVERY_MODE PRE_TEST
    PROPERTIES
        ENVIRONMENT "QT_PLUGIN_PATH=${FLEXRAW_QT_PLUGIN_PATH}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${FLEXRAW_VCPKG_BIN_PATH}"
)
