add_library(dcp_worker_core STATIC Plugin/PluginCatalog.cpp Task/TaskAdmission.cpp)
target_include_directories(dcp_worker_core PUBLIC ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_core PUBLIC dcp::execution_contract PRIVATE dcp::warnings)

# worker 使用 v2 proto target 编译的 RPC 桩代码，并通过 brpc 发起/接收 RPC 调用。
# 算法通过 brpc 插件进程执行，Worker 通过 RegisterPlugin RPC 接收插件自注册。
# 北向 HTTP 已切换为 cpp-httplib（src/master/Http/），Worker 不依赖 dcp_master_core。

# worker 核心逻辑沉淀为静态库，包含模型 B 自注册内核与 Master 调度接口，
# 供 dcp_worker 与 dcp_standalone_core 共用。
link_libraries(dcp::warnings)

add_library(dcp_worker_runtime STATIC
    App/WorkerApp.cpp
    App/WorkerConfig.cpp
    Task/TaskService.cpp
    Task/WorkerExecutionV2Rpc.cpp
    Master/MasterSession.cpp
    Plugin/PluginTypes.h
    Plugin/PluginDirectory.cpp
    Plugin/PluginClient.cpp
    Plugin/PluginService.cpp
    Plugin/PluginRegistrationV2Rpc.cpp
)

target_include_directories(dcp_worker_runtime
    PUBLIC
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# bellhop_core 不直接链接到 worker，算法执行通过独立插件进程完成。
# Plugin/ 子目录按 Directory/Client/Service/RegistrationRpc 拆分 Worker 插件职责。
target_link_libraries(dcp_worker_runtime
    PUBLIC
        dcp_worker_core
        dcp::brpc
        dcp::config
        dcp::plugin_identity
        dcp_protocol_master_v2
        dcp_protocol_plugin_v2
        dcp_protocol_worker_v2
        dcp::protocol_validation
    PRIVATE
        dcp::log
        dcp::identity
        dcp::net
        nlohmann_json::nlohmann_json
)


# worker 可执行文件保持轻量，仅保留进程入口。
add_executable(dcp_worker
    WorkerMain.cpp
)

target_include_directories(dcp_worker
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_worker
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::log
        dcp_worker_runtime
)
