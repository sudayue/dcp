# dcp_plugin_host — IPlugin 模型插件宿主进程
#
# HostExecutor 完成 plugin.yaml 解析、身份解析、dlopen IPlugin .so，
# 包装为 brpc PluginRuntimeService，向 Worker 自注册。

add_executable(dcp_plugin_host
    PluginHostConfig.cpp
    PluginHostMain.cpp
    PluginHostService.cpp
    Executor/HostExecutor.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/Identity/PluginIdentityResolver.cpp
)

target_include_directories(dcp_plugin_host
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src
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
        dcp_plugin_result_json
        OpenSSL::Crypto
        SQLite::SQLite3
        ${CMAKE_DL_LIBS}
)

set_target_properties(dcp_plugin_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugin_host"
)
