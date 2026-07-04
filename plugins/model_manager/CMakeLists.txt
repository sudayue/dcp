# dcp_model_manager — 模型管理业务插件（原 dcp_plugin_host）
#
# 通用模型管理插件：加载 .so 模型并管理注册/执行/健康探测。
# dcp_model_loader — 模型加载器 .so（原 dcp_generic_plugin）
#
# 通过 dlopen 加载预编译算法 .so，经 IPlugin 接口适配。

# ===== 模型管理可执行文件 =====

add_executable(dcp_model_manager
    ModelManagerMain.cpp
    ModelManagerService.cpp
    HostMainHelper.cpp
)

target_include_directories(dcp_model_manager
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/plugin/common
        ${PROJECT_SOURCE_DIR}/src/plugin/worker_runtime
)

target_link_libraries(dcp_model_manager
    PRIVATE
        dcp_common
        dcp_plugin_common
        dl
)

# ===== 模型加载器 .so =====

add_library(dcp_model_loader SHARED
    loader/GenericDylibPlugin.cpp
    loader/DylibLoader.cpp
)

target_include_directories(dcp_model_loader
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/loader
        ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_model_loader
    PRIVATE
        dcp::plugin_sdk
        dcp_external_includes
        pthread
        dl
)

set_target_properties(dcp_model_loader PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/model_manager/bin"
)
