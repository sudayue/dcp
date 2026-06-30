# dcp_plugin_runtime — 插件运行时库（worker/standalone/PluginHost 共用）
#
# 沉淀插件运行时实现：manifest 解析、ZIP 解压、元数据存储、进程入口辅助、
# benchmark catalog。Master 不依赖此库（Master 不直接管理插件）。
# SDK 头（IPlugin/PluginManifest/PluginConstants/PluginMeta）由父目录 src/plugin/ 提供。

add_library(dcp_plugin_runtime STATIC
    BenchmarkCatalog.cpp
    PluginManifest.cpp
    PluginMainHelper.cpp
    PluginUtils.cpp
    PluginMetaStore.cpp
)

target_include_directories(dcp_plugin_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_plugin_runtime
    PUBLIC
        dcp_common
)

# 通用 wrapper .so（独立 SHARED 目标，供 PluginHost 运行时 dlopen 加载）
add_subdirectory(generic)
