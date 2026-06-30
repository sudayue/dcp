# dcp_plugin_host — 通用插件宿主进程，替代每个插件的独立可执行文件
#
# 通过 --library 参数指定插件 .so 路径，dlopen 加载后暴露为 brpc 服务。

add_executable(dcp_plugin_host
    PluginHostMain.cpp
    PluginHostService.cpp
)

target_include_directories(dcp_plugin_host
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/plugin/runtime
)

target_link_libraries(dcp_plugin_host PRIVATE
    dcp_common
    dcp_plugin_runtime
    dl
    OpenSSL::Crypto
)

set_target_properties(dcp_plugin_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin"
)
