cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    option(FLEXRAW_ENGINE_BUILD_TESTS "Build standalone neutral processing tests" ON)
    get_filename_component(FLEXRAW_REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

    # Toolchain 초기화 전에 기존 manifest의 processing feature만 선택합니다.
    set(VCPKG_MANIFEST_DIR "${FLEXRAW_REPOSITORY_ROOT}" CACHE PATH "Flexraw dependency manifest")
    set(VCPKG_MANIFEST_NO_DEFAULT_FEATURES ON CACHE BOOL "Exclude Desktop dependency defaults")
    if(FLEXRAW_ENGINE_BUILD_TESTS)
        set(VCPKG_MANIFEST_FEATURES "portable-processing;tests" CACHE STRING "Standalone engine dependencies")
    else()
        set(VCPKG_MANIFEST_FEATURES "portable-processing" CACHE STRING "Standalone engine dependencies")
    endif()

    project(flexraw_engine LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    set(FLEXRAW_ENGINE_STANDALONE ON)

    if(FLEXRAW_BUILD_DESKTOP OR FLEXRAW_BUILD_WORKER OR FLEXRAW_BUILD_MCP OR FLEXRAW_BUILD_CLI OR
       FLEXRAW_BUILD_PORTABLE_TESTS)
        message(FATAL_ERROR "The standalone Engine entry does not compose Product, publication or portable client tests.")
    endif()
    if(MSVC)
        add_compile_options(/permissive- /W4)
    endif()

    find_package(lcms2 CONFIG REQUIRED)
    find_package(libraw CONFIG REQUIRED)
    find_package(PNG REQUIRED)

    foreach(module IN ITEMS types image raw develop geometry color export render)
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../core/${module}" "core/${module}")
    endforeach()
endif()

# 기존 concrete processing target만 묶는 aggregate입니다.
add_library(flexraw_engine INTERFACE)
target_link_libraries(flexraw_engine INTERFACE
    flexraw_core_types_neutral
    flexraw_core_image
    flexraw_core_raw_processing
    flexraw_core_develop_processing
    flexraw_core_geometry_processing
    flexraw_core_color_processing
    flexraw_core_export_processing
    flexraw_core_export_png
    flexraw_core_render_processing
)

if(FLEXRAW_ENGINE_STANDALONE)
    foreach(forbidden IN ITEMS
            Qt6::Core Qt6::Gui Qt6::Widgets
            flexraw_core_client flexraw_core_types flexraw_core_export_file flexraw_core_render_portable
            flexraw_product_runtime flexraw_app flexraw_cli_adapter flexraw_mcp_adapter)
        if(TARGET ${forbidden})
            message(FATAL_ERROR "Standalone Engine boundary includes forbidden target: ${forbidden}")
        endif()
    endforeach()
    get_property(imported_targets DIRECTORY PROPERTY IMPORTED_TARGETS)
    foreach(imported_target IN LISTS imported_targets)
        if(imported_target MATCHES "^Qt[0-9]*::|[Ee]xiv2")
            message(FATAL_ERROR "Standalone Engine imported a forbidden dependency: ${imported_target}")
        endif()
    endforeach()

    if(FLEXRAW_ENGINE_BUILD_TESTS)
        enable_testing()
        find_package(GTest CONFIG REQUIRED)
        add_executable(flexraw_engine_tests
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/bayer_demosaic_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/color_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/develop_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/hsl_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/local_mask_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/local_mask_recipe_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/local_exposure_develop_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/export_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/geometry_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/preview_projection_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/owned_rgba8_image_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/raw_processing_portable_test.cpp"
            "${FLEXRAW_REPOSITORY_ROOT}/tests/portable/png_render_processing_test.cpp"
        )
        set_target_properties(flexraw_engine_tests PROPERTIES
            AUTOMOC OFF
            AUTOUIC OFF
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
        )
        target_link_libraries(flexraw_engine_tests PRIVATE flexraw_engine GTest::gtest_main PNG::PNG)
        if(MSVC)
            target_compile_options(flexraw_engine_tests PRIVATE /utf-8)
        endif()
        include(GoogleTest)
        gtest_discover_tests(flexraw_engine_tests DISCOVERY_MODE PRE_TEST)
    endif()
endif()
