# Bellhop 插件：独立进程，实现 dcp.plugin.v1.PluginRuntimeService
#
# 插件只需实现 Execute()；Handshake / HealthCheck 由 PluginServiceBase 提供；
# 进程启动样板（gflags 解析、manifest 加载、brpc Server 注册、动态端口绑定、
# 启动通知）由 PluginMainHelper::RunPluginMain 封装。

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

# dcp_common 已传递提供 gflags、yaml-cpp、brpc、protobuf 等依赖
target_link_libraries(dcp_plugin_bellhop PRIVATE dcp_common bellhop_core)

# 与 plugin.yaml 中 entry: bin/dcp_plugin_bellhop 一致
set_target_properties(dcp_plugin_bellhop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/bin"
)

# 与 bellhop/第三方头告警策略解耦
target_compile_options(dcp_plugin_bellhop PRIVATE -Wno-error)

# 将 plugin.yaml 复制到构建树，测试可通过 DCP_TEST_PLUGIN_PACKAGE_DIR 加载
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
