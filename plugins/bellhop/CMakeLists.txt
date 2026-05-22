# Bellhop 插件：实现 IPlugin 接口，编译为动态库（.so）
#
# 框架通过以下两种方式加载：
# - PluginRuntimeDylib（dlopen 进程内调用）：单机模式
# - PluginHost（通用宿主进程 + brpc RPC）：分布式 Worker 模式

add_library(dcp_bellhop_plugin SHARED
    src/BellhopPlugin.cpp
    src/BellhopCompute.cpp
)

target_include_directories(dcp_bellhop_plugin
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_bellhop_plugin PRIVATE dcp_common bellhop_core dl)

set_target_properties(dcp_bellhop_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/lib"
)

target_compile_options(dcp_bellhop_plugin PRIVATE -Wno-error)

# 将 plugin.yaml 复制到构建树
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
