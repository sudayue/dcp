# Bellhop DCP plugin process - compiles to dcp_plugin_bellhop
# Links against bellhop_core for bhc_interface

add_executable(dcp_plugin_bellhop
    BellhopPluginService.cpp
    BellhopPluginMain.cpp
)

target_include_directories(dcp_plugin_bellhop
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
        ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_plugin_bellhop PRIVATE dcp_common bellhop_core gflags)

set_target_properties(dcp_plugin_bellhop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/bin"
)

target_compile_options(dcp_plugin_bellhop PRIVATE -Wno-error)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
