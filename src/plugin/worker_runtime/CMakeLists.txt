# dcp_plugin_worker_runtime — Worker 侧插件管理库
#
# 包含插件注册接收、路由表、元数据存储、PluginRuntime 抽象接口。
# 仅 dcp_worker_core 链接此库。

add_library(dcp_plugin_worker_runtime STATIC
    PluginMetaStore.cpp
    PluginRegService.cpp
    ModelRegistry.cpp
)

target_include_directories(dcp_plugin_worker_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_plugin_worker_runtime PUBLIC dcp_plugin_common)
