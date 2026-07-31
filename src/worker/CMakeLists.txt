# worker 使用 dcp_protocol 编译的 RPC 桩代码，并通过 brpc 发起/接收 RPC 调用。
# 算法通过 brpc 插件进程执行，Worker 通过 RegisterPlugin RPC 接收插件自注册。
# 北向 master_http.pb.h 不进入共享协议目标，Worker 不依赖 dcp_master_core。

# worker 核心逻辑沉淀为静态库，包含模型 B 自注册内核与 Master 调度接口，
# 供 dcp_worker 与 dcp_standalone_core 共用。
add_library(dcp_worker_core STATIC
    WorkerApp.cpp
    WorkerComponent.cpp
    Runtime/WorkerSchedulerClient.cpp
    Runtime/WorkerRegistrationRecovery.cpp
    Runtime/WorkerJobEventDispatcher.cpp
    Runtime/WorkerSnapshotState.cpp
    Runtime/WorkerSnapshotReporter.cpp
    Service/WorkerExecutionServiceImpl.cpp
    Plugin/Client/PluginChannelPool.cpp
    Plugin/Client/PluginClient.cpp
    Plugin/Health/PluginHealthMonitor.cpp
    Plugin/PluginManager.cpp
    Plugin/PluginRegistry.cpp
    Plugin/Directory/PluginDirectory.cpp
    Plugin/Snapshot/PluginSnapshotBuilder.cpp
    Plugin/Store/PluginRuntimeStore.cpp
    Plugin/Registration/PluginRegistrationService.cpp
    Plugin/Registration/PluginRegistrationValidator.cpp
    Task/ExecutionCapacity.cpp
    Task/TaskCoordinator.cpp
)

target_include_directories(dcp_worker_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# bellhop_core 不直接链接到 worker，算法执行通过独立插件进程完成。
# Plugin/ 子目录按 Directory/Client/Health/Store/Snapshot/Registration 拆分 Worker 插件职责。
target_link_libraries(dcp_worker_core
    PUBLIC
        dcp::brpc
        dcp::config
        dcp::protocol
        dcp::protocol_validation
        dcp::plugin_sdk
    PRIVATE
        dcp::log
        dcp::identity
        nlohmann_json::nlohmann_json
        SQLite::SQLite3
)

target_compile_options(dcp_worker_core PRIVATE -Wno-error)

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
        dcp_worker_core
)
