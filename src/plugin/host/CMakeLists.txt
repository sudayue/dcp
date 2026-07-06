# dcp_plugin_host — 框架插件宿主进程
#
# 通用宿主：dlopen 各插件 .so（源码插件的 IPlugin .so 或 model_loader 的 ZIP wrapper），
# 包装为 brpc PluginRuntimeService，向 Worker 自注册。对 ZIP 机制一无所知（路线 A）。

add_executable(dcp_plugin_host
    PluginHostMain.cpp
    PluginHostService.cpp
    HostMainHelper.cpp
    PluginManifestLoader.cpp
)

target_include_directories(dcp_plugin_host
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_plugin_host
    PRIVATE
        dcp_common
        dl
)

set_target_properties(dcp_plugin_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugin_host"
)
