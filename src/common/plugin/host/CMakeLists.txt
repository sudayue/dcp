# PluginHost：通用插件宿主进程，替代每个插件的独立可执行文件
#
# 通过 --library 参数指定插件 .so 路径，dlopen 加载后暴露为 brpc 服务。

add_executable(dcp_PluginHost
    PluginHostMain.cpp
    PluginHostService.cpp
)

target_include_directories(dcp_PluginHost
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_PluginHost PRIVATE dcp_common dl ${OpenSSL_Crypto_LIBRARY})

set_target_properties(dcp_PluginHost PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin"
)
