# Bellhop DCP plugin — builds dcp_plugin_bellhop; links bellhop_core (from src/algorithm).

add_executable(dcp_plugin_bellhop
    src/BellhopPluginService.cpp
    src/BellhopPluginMain.cpp
)

target_include_directories(dcp_plugin_bellhop
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_plugin_bellhop PRIVATE dcp_common bellhop_core dcp::gflags)

set_target_properties(dcp_plugin_bellhop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/bin"
)

target_compile_options(dcp_plugin_bellhop PRIVATE -Wno-error)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
