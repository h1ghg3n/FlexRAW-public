# geometry — canonical crop planning, RGBA8 application and Qt compatibility sequencing

add_library(flexraw_core_geometry_processing STATIC)

set_target_properties(flexraw_core_geometry_processing PROPERTIES
    AUTOMOC OFF
    AUTOUIC OFF
)

target_sources(flexraw_core_geometry_processing PRIVATE
    geometry_processing.cpp
    geometry_processing.h
    local_mask_geometry.cpp
    local_mask_geometry.h
    preview_projection.cpp
    preview_projection.h
)

target_include_directories(flexraw_core_geometry_processing PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(flexraw_core_geometry_processing PUBLIC
    flexraw_core_image
    flexraw_core_types_neutral
)

if(MSVC)
    target_compile_options(flexraw_core_geometry_processing PRIVATE /utf-8)
endif()

if(FLEXRAW_BUILD_DESKTOP OR FLEXRAW_BUILD_WORKER OR FLEXRAW_BUILD_MCP)

add_library(flexraw_core_geometry_qt_adapter STATIC)

target_sources(flexraw_core_geometry_qt_adapter PRIVATE
    develop_geometry_qt_adapter.cpp
    develop_geometry_qt_adapter.h
    geometry_qt_adapter.cpp
    geometry_qt_adapter.h
)

target_include_directories(flexraw_core_geometry_qt_adapter PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(flexraw_core_geometry_qt_adapter
    PUBLIC
        flexraw_core_develop
        flexraw_core_geometry_processing
        Qt6::Gui
)

endif()
