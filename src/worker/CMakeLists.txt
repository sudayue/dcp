# worker 使用 dcp_common 编译的 RPC 桩代码，并通过 brpc 发起/接收 RPC 调用。
# 算法通过 brpc 插件进程执行，worker 维护插件运行时与路由映射。
# Protobuf 由 dcp_common 提供，无需 find_package

# worker 核心逻辑沉淀为静态库，便于单测复用任务执行链路。
add_library(dcp_worker_core STATIC
    WorkerApp.cpp
    runtime/WorkerSchedulerClient.cpp
    service/WorkerServiceImpl.cpp
)

target_include_directories(dcp_worker_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_BINARY_DIR}/src/master
)

# bellhop_core 不直接链接到 worker，算法执行通过独立插件进程完成。
target_link_libraries(dcp_worker_core PUBLIC dcp_common dcp_master_core dcp::gflags)

target_compile_options(dcp_worker_core PRIVATE -Wno-error)

# worker 可执行文件保持轻量，仅保留进程入口。
add_executable(dcp_worker
    WorkerMain.cpp
)

target_include_directories(dcp_worker
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_worker PRIVATE dcp_worker_core dcp::gflags)
