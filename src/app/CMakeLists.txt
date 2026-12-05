# app — production Composition Root

add_library(flexraw_app STATIC)

target_sources(flexraw_app PRIVATE
    application_context.cpp
    application_context.h
    desktop_launch_options.cpp
    desktop_launch_options.h
    managed_catalog_session.cpp
    managed_catalog_session.h
)

target_include_directories(flexraw_app PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(flexraw_app
    PUBLIC
        flexraw_ui_mainwindow
    PRIVATE
        flexraw_product_runtime
        flexraw_core_orchestration
        flexraw_core_preview
        flexraw_platform_current
        flexraw_ui_export
        flexraw_ui_facade
        flexraw_ui_settings
        flexraw_worker_export_adapter
        flexraw_worker_health_adapter
        Qt6::Core
)

if(WIN32)
    target_link_libraries(flexraw_app PRIVATE
        flexraw_platform_windows
        flexraw_platform_windows_desktop
    )
endif()
