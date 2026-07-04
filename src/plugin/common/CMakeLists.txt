# dcp_plugin_common — 插件子系统公共工具库（host/worker 双方共用）
#
# 包含 ZIP 解压/扫描、manifest 解析、握手协议、catalog 解析。

add_library(dcp_plugin_common STATIC
    PluginUtils.cpp
    PluginManifest.cpp
    PluginMainHelper.cpp
    BenchmarkCatalog.cpp
)

target_include_directories(dcp_plugin_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_plugin_common PUBLIC dcp_common)
