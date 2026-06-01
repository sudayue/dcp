# dcp_plugin_sdk — Minimal header-only SDK for DCP plugin authors.
#
# 头文件单一事实源：${PROJECT_SOURCE_DIR}/src/common/plugin/
# 本目录仅包含 CMake 包定义，不复制头文件。
#
# Provides the three headers a plugin needs to implement IPlugin:
#   - IPlugin.h          (abstract interface, ExecutionContext/Result)
#   - PluginManifest.h   (plain struct, plugin metadata)
#   - PluginConstants.h  (error codes, protocol version)
#
# Zero link-time dependencies.  No protobuf, brpc, gflags, or yaml-cpp.
#
# --- 在 DCP 源码树内使用 ---
#   target_link_libraries(my_plugin PRIVATE dcp::plugin_sdk)
#
# --- 独立插件仓库使用 ---
#   方式 1：复制 src/common/plugin/{IPlugin,PluginManifest,PluginConstants}.h 到插件仓库
#   方式 2：cmake --install build --prefix /usr/local && find_package(dcp_plugin_sdk)

add_library(dcp_plugin_sdk INTERFACE)
add_library(dcp::plugin_sdk ALIAS dcp_plugin_sdk)

target_include_directories(dcp_plugin_sdk INTERFACE
    # 源码树内构建：指向 src/common/plugin/（单一事实源）
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/common>
    # 安装后使用
    $<INSTALL_INTERFACE:include>
)

target_compile_features(dcp_plugin_sdk INTERFACE cxx_std_17)

# ===== 安装规则 =====
# 从 src/common/plugin/（单一事实源）安装头文件，避免两份拷贝漂移

install(FILES
    ${PROJECT_SOURCE_DIR}/src/common/plugin/IPlugin.h
    ${PROJECT_SOURCE_DIR}/src/common/plugin/PluginManifest.h
    ${PROJECT_SOURCE_DIR}/src/common/plugin/PluginConstants.h
    DESTINATION include/plugin
)

install(TARGETS dcp_plugin_sdk
    EXPORT dcp_plugin_sdkTargets
)

install(EXPORT dcp_plugin_sdkTargets
    NAMESPACE dcp::
    DESTINATION lib/cmake/dcp_plugin_sdk
)
