# dcp_plugin — Plugin Runtime、ModelHost 与 PluginHost 子树。
#
# IPlugin.h 与 PluginConstants.h 是仓库内部合同；当前不安装、不导出公共接口目标。
# ZIP Model 由 ModelExecutor 按 model_info.json 中的动态函数名和签名加载。

link_libraries(dcp::warnings)

# 插件静态身份只读解析器：plugin.db（SQLite）边界收窄在本目标内。
add_library(dcp_plugin_identity_resolver STATIC
    Identity/PluginIdentityResolver.cpp
)
target_include_directories(dcp_plugin_identity_resolver PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(dcp_plugin_identity_resolver PUBLIC cxx_std_17)
target_link_libraries(dcp_plugin_identity_resolver
    PUBLIC
        dcp::plugin_identity
    PRIVATE
        SQLite::SQLite3
)

# Plugin 进程共享核心：配置加载、宿主生命周期骨架、统一 RPC Runtime、注册会话与 verify 输出合同。
add_library(dcp_plugin_runtime STATIC
    Core/PackagePath.cpp
    Core/PluginHostAppBase.cpp
    Core/PluginRegistrationClientV2.cpp
    Core/PluginProcessConfig.cpp
    Core/PluginRuntime.cpp
    Core/PluginRuntimeV2Adapter.cpp
    Core/PluginVerify.cpp
    Core/RegistrationSession.cpp
)
target_include_directories(dcp_plugin_runtime PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(dcp_plugin_runtime PUBLIC cxx_std_17)
target_link_libraries(dcp_plugin_runtime
    PUBLIC
        dcp::log
        dcp::plugin_identity
        dcp_protocol_plugin_v2
        dcp_protocol_worker_v2
        protobuf::libprotobuf
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::identity
        dcp::net
        dcp_plugin_identity_resolver
        nlohmann_json::nlohmann_json
)

# ZIP Model 宿主。
add_subdirectory(Model)

# IPlugin 源码插件宿主。
add_subdirectory(Host)
