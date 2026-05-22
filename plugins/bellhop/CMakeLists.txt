# Bellhop 插件：实现 IPlugin 接口，编译为动态库（.so）
#
# 框架可通过以下两种方式加载：
# - PluginRuntimeDylib（dlopen 进程内调用）：单机模式
# - PluginHost（通用宿主进程 + brpc RPC）：分布式 Worker 模式
#
# 同时保留原有的 dcp_plugin_bellhop 可执行文件构建（向后兼容）。

# ===== 新：IPlugin 动态库 =====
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

# ===== 旧：独立可执行文件（向后兼容，保留至下个大版本） =====
add_executable(dcp_plugin_bellhop
    src/BellhopPluginService.cpp
    src/BellhopPluginMain.cpp
    src/BellhopCompute.cpp
)

target_include_directories(dcp_plugin_bellhop
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_plugin_bellhop PRIVATE dcp_common bellhop_core)

set_target_properties(dcp_plugin_bellhop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/bin"
)

target_compile_options(dcp_plugin_bellhop PRIVATE -Wno-error)

# 将 plugin.yaml 复制到构建树
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
