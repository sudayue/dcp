# dcp_plugin — 插件子系统子树：SDK 头 + 框架宿主
#
# 本目录同时是插件 SDK 头（IPlugin/PluginConstants）的单一事实源；
# PluginManifest struct 已并入 IPlugin.h，不再单独成文。
# dcp::plugin_sdk 为 header-only INTERFACE 库，供外部插件作者与内部模块共用。

# ========== dcp_plugin_sdk（header-only INTERFACE 库） ==========

add_library(dcp_plugin_sdk INTERFACE)
add_library(dcp::plugin_sdk ALIAS dcp_plugin_sdk)

target_include_directories(dcp_plugin_sdk INTERFACE
    # 源码树内构建：指向 src/，使 #include "plugins/xxx.h" 解析到 src/plugins/xxx.h
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
    # 安装后使用
    $<INSTALL_INTERFACE:include>
)

target_compile_features(dcp_plugin_sdk INTERFACE cxx_std_11)

# 插件经 SDK 获得基础日志能力（dcp::log：spdlog + utils/log.h），依赖方向：SDK → log（基础）
# 仅构建期依赖：安装后的外部插件自带 spdlog，不强制导出 dcp_log
target_link_libraries(dcp_plugin_sdk INTERFACE $<BUILD_INTERFACE:dcp::log>)

# SDK 目标创建后再启用一方告警，避免把 DCP 的 -Werror 传播给仓库外插件。
link_libraries(dcp::warnings)

# 插件算法 JSON 输出到协议 Struct 的唯一转换点；Master/Worker 不依赖其实现。
# Plugin 进程共享核心：配置加载、统一 RPC Runtime 与注册会话。
# 复用既有目标，避免为单个配置类型再建立微型库。
add_library(dcp_plugin_runtime STATIC
    Core/PluginProcessConfig.cpp
    Core/PluginRuntime.cpp
    Core/RegistrationSession.cpp
)
target_include_directories(dcp_plugin_runtime PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(dcp_plugin_runtime PUBLIC cxx_std_17)
target_link_libraries(dcp_plugin_runtime
    PUBLIC
        dcp::log
        dcp::protocol
        protobuf::libprotobuf
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::plugin_sdk
        dcp::net
)

# ===== 安装规则 =====
# 从本目录（单一事实源）安装公共 SDK 头到 include/plugins/，避免两份拷贝漂移。

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/IPlugin.h
    ${CMAKE_CURRENT_SOURCE_DIR}/PluginConstants.h
    DESTINATION include/plugins
)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/PluginTypes.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/PluginExecutor.h
    DESTINATION include/plugins/Core
)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/Identity/PluginIdentityResolver.h
    DESTINATION include/plugins/Identity
)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/sdk/DcpModelApi.h
    DESTINATION include/plugins/sdk
)

install(TARGETS dcp_plugin_sdk
    EXPORT dcp_plugin_sdkTargets
)

install(EXPORT dcp_plugin_sdkTargets
    NAMESPACE dcp::
    DESTINATION lib/cmake/dcp_plugin_sdk
)

# ========== ModelHost 可执行文件 ==========

add_subdirectory(Model)

# ========== 框架宿主 ==========

add_subdirectory(Host)
