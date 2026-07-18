# Standalone 模式：单进程，复用 JobManager + WorkerComponent
#
# 统一架构：
# - 复用 JobManager 的所有业务逻辑
# - 通过 WorkerComponentAdapter 将 dcp_worker_core 能力适配到 Master 应用接口
# - 插件通过 RegisterPlugin RPC 自注册到 WorkerComponent

# standalone 核心逻辑（仅包含应用管理，业务逻辑复用 dcp_master_core + dcp_worker_core）
add_library(dcp_standalone_core STATIC
    StandaloneApp.cpp
    StandaloneConfig.cpp
    Adapter/WorkerComponentAdapter.cpp
)

target_include_directories(dcp_standalone_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_standalone_core
    PUBLIC
        dcp::brpc
        dcp::config
        dcp_master_http_protocol
    PRIVATE
        dcp::log
        dcp::plugin_sdk
        dcp_master_core
        dcp_worker_core
)

target_compile_options(dcp_standalone_core PRIVATE -Wno-error)

# standalone 可执行文件
add_executable(dcp_standalone
    StandaloneMain.cpp
)

target_include_directories(dcp_standalone
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_standalone
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::log
        dcp_standalone_core
)
