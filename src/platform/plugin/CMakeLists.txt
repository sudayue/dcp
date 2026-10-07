# 通用 Plugin Runtime、RPC、配置和生命周期，不构建具体插件。
#
# PluginConstants.h 是仓库内部共享常量；当前不安装、不导出公共插件接口目标。
# ZIP Model 由 ModelExecutor 按 model_info.json 中的动态函数名和签名加载。

link_libraries(dcp::warnings)

# 插件静态身份只读解析器：plugin.db（SQLite）边界收窄在本目标内。
add_library(dcp_plugin_identity_resolver STATIC
    Identity/PluginIdentityResolver.cpp
)
target_include_directories(dcp_plugin_identity_resolver PUBLIC ${PROJECT_SOURCE_DIR}/src/platform)
target_compile_features(dcp_plugin_identity_resolver PUBLIC cxx_std_17)
target_link_libraries(dcp_plugin_identity_resolver
    PUBLIC
        dcp::plugin_identity
    PRIVATE
        SQLite::SQLite3
)

add_library(dcp_plugin_runtime STATIC
    WorkflowContext.cpp
    Runtime/PluginRuntime.cpp
    Runtime/ExecutionTracker.cpp
    Runtime/RegistrationSession.cpp
    Runtime/RuntimeActivity.cpp
    Runtime/RuntimeAdmission.cpp
    Runtime/WorkflowRuntime.cpp)
target_include_directories(dcp_plugin_runtime PUBLIC ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_plugin_runtime PUBLIC dcp::execution_contract PRIVATE dcp::log dcp::brpc dcp::identity)

add_library(dcp_plugin_rpc STATIC
    Rpc/PluginRegistrationClient.cpp
    Rpc/PluginRuntimeRpc.cpp)
target_include_directories(dcp_plugin_rpc PUBLIC ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_plugin_rpc
    PUBLIC dcp_plugin_runtime dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp_data_rpc
    PRIVATE dcp_protocol_node_v4 dcp::brpc dcp::identity dcp::net dcp::log)

add_library(dcp_plugin_app STATIC
    App/PluginHostApp.cpp App/PluginProcessOptions.cpp)
target_include_directories(dcp_plugin_app PUBLIC ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_plugin_app
    PUBLIC dcp_plugin_runtime
    PRIVATE dcp_plugin_rpc dcp_plugin_identity_resolver dcp_task_client dcp_execution_control_client dcp_data_rpc dcp::brpc dcp::config dcp::identity dcp::net dcp::log
            nlohmann_json::nlohmann_json)
