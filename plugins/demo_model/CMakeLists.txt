# Demo Model 插件：源码构建，手写 IPlugin 实现（与 bellhop 同范式）
#
# 算法（demo_algo.cpp）直接链接进 IPlugin .so，无需 dlopen。
# 不使用 model_info.json / GenericDylibPlugin（ZIP 机制归 model_manager）。

add_library(dcp_demo_model_plugin SHARED
    src/DemoModelPlugin.cpp
    src/demo_algo.cpp
)

target_include_directories(dcp_demo_model_plugin
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(dcp_demo_model_plugin
    PRIVATE
        dcp::plugin_sdk
)

target_compile_options(dcp_demo_model_plugin PRIVATE -Wno-error)

set_target_properties(dcp_demo_model_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/demo_model/lib"
)

# 复制 plugin.yaml 到构建树
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/demo_model/plugin.yaml
    COPYONLY
)
