# dcp_plugin_common — 插件子系统公共工具库（host/worker 双方共用）
#
# 包含 ZIP 解压、manifest（plugin.yaml）解析、握手协议。
# model_info.json 解析 / SHA256 / catalog 等 ZIP 机制已迁至 plugins/model_manager/。

add_library(dcp_plugin_common STATIC
    PluginUtils.cpp
    PluginManifest.cpp
    PluginMainHelper.cpp
)

target_include_directories(dcp_plugin_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_plugin_common PUBLIC dcp_common)
