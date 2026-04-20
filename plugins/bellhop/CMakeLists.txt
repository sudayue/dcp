# Bellhop 示例插件：独立进程，实现 dcp.plugin.v1.PluginRuntimeService（proto 由 dcp_common 生成）。
# 须在根 CMakeLists.txt 中 add_subdirectory(src) 之后加入，以便依赖 bellhop_core 与 dcp_common。

add_executable(dcp_plugin_bellhop
    src/BellhopPluginService.cpp
    src/BellhopPluginMain.cpp
)

# 插件私有源码；src/common 与 src/common/plugin 用于包含共享头及 plugin_runtime.pb.h 的包含链。
target_include_directories(dcp_plugin_bellhop
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

# dcp_common：日志、plugin 运行时与生成的 plugin_runtime 桩；bellhop_core：算法库；gflags：入口参数；yaml-cpp：读取 plugin.yaml。
target_link_libraries(dcp_plugin_bellhop PRIVATE dcp_common bellhop_core dcp::gflags dcp::yaml_cpp)

# 与 plugin.yaml 中 entry: bin/dcp_plugin_bellhop 一致，使「包根/bin/可执行文件」路径成立。
set_target_properties(dcp_plugin_bellhop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/bin"
)

# 与 bellhop/第三方头告警策略解耦，避免 -Werror 阻断构建。
target_compile_options(dcp_plugin_bellhop PRIVATE -Wno-error)

# 将清单复制到构建树 plugins/bellhop/，测试可通过 DCP_TEST_PLUGIN_PACKAGE_DIR 指向该目录加载整包。
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
