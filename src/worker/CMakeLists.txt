# worker 使用 dcp_common 编译的 RPC 桩代码，并通过 brpc 发起/接收 RPC 调用。
# 算法通过 brpc 插件进程执行，Worker 通过 RegisterModel RPC 接收插件自注册。
# MasterHttp.pb.h 由 dcp_common 编译，Worker 不再依赖 dcp_master_core。

# worker 核心逻辑沉淀为静态库，包含模型 B 自注册内核与 Master 调度接口，
# 供 dcp_worker 与 dcp_standalone_core 共用。
add_library(dcp_worker_core STATIC
    WorkerApp.cpp
    WorkerComponent.cpp
    runtime/WorkerSchedulerClient.cpp
    service/WorkerServiceImpl.cpp
    plugin_manager/PluginRegistry.cpp
    plugin_manager/PluginRegService.cpp
    plugin_manager/PluginMetaStore.cpp
    plugin_manager/PluginZipExtractor.cpp
)

target_include_directories(dcp_worker_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# bellhop_core 不直接链接到 worker，算法执行通过独立插件进程完成。
# plugin_manager/ 子目录内含 PluginRegistry/PluginRegService/PluginMetaStore/PluginRuntime
# 与 PluginZipExtractor（启动期 ZIP 解压），均为 Worker 侧插件管理职责。
target_link_libraries(dcp_worker_core PUBLIC dcp_common)

target_compile_options(dcp_worker_core PRIVATE -Wno-error)

# worker 可执行文件保持轻量，仅保留进程入口。
add_executable(dcp_worker
    WorkerMain.cpp
)

target_include_directories(dcp_worker
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_worker PRIVATE dcp_worker_core)
