# Standalone 模式：同一进程组合正式 MasterApp 与 WorkerApp。
# Master 与 Worker 仍通过 localhost RPC 通信，Plugin 仍主动注册到 Worker。

# standalone 核心逻辑（仅包含应用管理，业务逻辑复用 dcp_master_core + dcp_worker_core）
link_libraries(dcp::warnings)

add_library(dcp_standalone_core STATIC
    App/StandaloneApp.cpp
    App/StandaloneConfig.cpp
)

target_include_directories(dcp_standalone_core
    PUBLIC
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_standalone_core
    PUBLIC
        dcp::brpc
        dcp::config
        dcp_master_http_protocol
    PRIVATE
        dcp::log
        dcp::net
        dcp_master_core
        dcp_worker_core
)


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
