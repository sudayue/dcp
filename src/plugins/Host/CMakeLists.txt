# dcp_plugin_host — IPlugin 模型插件宿主进程
#
# dlopen 源码插件的 IPlugin .so，包装为 brpc PluginRuntimeService，向 Worker 自注册。

add_library(dcp_host_registry STATIC Registry/HostRegistry.cpp)
target_include_directories(dcp_host_registry PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_host_registry PUBLIC SQLite::SQLite3)

add_executable(dcp_plugin_host
    PluginHostConfig.cpp
    PluginHostMain.cpp
    PluginHostService.cpp
    PluginManifestLoader.cpp
)

target_include_directories(dcp_plugin_host
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_plugin_host
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::log
        dcp::identity
        dcp::plugin_sdk
        dcp::protocol
        dcp::yaml_cpp
        dcp_plugin_registration
        dcp_plugin_execution
        dcp_host_registry
        dcp_plugin_result_json
        OpenSSL::Crypto
        ${CMAKE_DL_LIBS}
)

set_target_properties(dcp_plugin_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugin_host"
)
