# dcp_plugin — 插件子系统子树：SDK 头 + 公共工具 + worker 侧管理
#
# 本目录同时是插件 SDK 头（IPlugin/PluginManifest/PluginConstants/PluginMeta）的单一事实源。
# dcp::plugin_sdk 为 header-only INTERFACE 库，供外部插件作者与内部模块共用。
# Master 不依赖 dcp_plugin_common/dcp_plugin_worker_runtime（Master 不直接管理插件）。

# ========== dcp_plugin_sdk（header-only INTERFACE 库） ==========

add_library(dcp_plugin_sdk INTERFACE)
add_library(dcp::plugin_sdk ALIAS dcp_plugin_sdk)

target_include_directories(dcp_plugin_sdk INTERFACE
    # 源码树内构建：指向 src/，使 #include "plugin/xxx.h" 解析到 src/plugin/xxx.h
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
    # 安装后使用
    $<INSTALL_INTERFACE:include>
)

target_compile_features(dcp_plugin_sdk INTERFACE cxx_std_11)

# 插件经 SDK 获得基础日志能力（dcp::log：spdlog + utils/log.h），依赖方向：SDK → log（基础）
# 仅构建期依赖：安装后的外部插件自带 spdlog，不强制导出 dcp_log
target_link_libraries(dcp_plugin_sdk INTERFACE $<BUILD_INTERFACE:dcp::log>)

# ===== 安装规则 =====
# 从本目录（单一事实源）安装公共 SDK 头到 include/plugin/，避免两份拷贝漂移。
# PluginMeta.h 为内部共享类型，不对外安装。

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/IPlugin.h
    ${CMAKE_CURRENT_SOURCE_DIR}/PluginManifest.h
    ${CMAKE_CURRENT_SOURCE_DIR}/PluginConstants.h
    DESTINATION include/plugin
)

install(TARGETS dcp_plugin_sdk
    EXPORT dcp_plugin_sdkTargets
)

install(EXPORT dcp_plugin_sdkTargets
    NAMESPACE dcp::
    DESTINATION lib/cmake/dcp_plugin_sdk
)

# ========== 插件运行时库 ==========

add_subdirectory(common)
add_subdirectory(host)
add_subdirectory(worker_runtime)
