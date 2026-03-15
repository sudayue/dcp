# worker 使用 dcp_common 编译的 RPC 桩代码，并通过 brpc 发起/接收 RPC 调用。
# 算法通过 PluginLoader 动态加载 .so 插件，不再直接链接 bellhop_core。
find_package(Protobuf REQUIRED)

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

# third_party 头文件作为 SYSTEM include，避免三方告警被提升为错误。
target_include_directories(dcp_worker_core
    SYSTEM
    PUBLIC
        ${DCP_THIRD_PARTY_INCLUDE}
        ${Protobuf_INCLUDE_DIRS}
)

# bellhop_core 不再直接链接（通过插件 .so 间接依赖）
# dl 用于 PluginLoader 的 dlopen/dlsym
target_link_libraries(dcp_worker_core PUBLIC dcp_common dcp_master_core gflags ${DCP_BRPC_LIB} ${Protobuf_LIBRARIES} dl)

target_compile_options(dcp_worker_core PRIVATE -Wno-error)

# worker 可执行文件保持轻量，仅保留进程入口。
add_executable(dcp_worker
    WorkerMain.cpp
)

target_include_directories(dcp_worker
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_worker PRIVATE dcp_worker_core gflags)
