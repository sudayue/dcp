# Standalone 模式：单进程，复用 MasterServiceImpl + WorkerComponentExecutor
#
# 统一架构：
# - 复用 MasterServiceImpl 的所有业务逻辑
# - 通过 WorkerComponentExecutor 复用 dcp_worker_core 的模型 B 自注册/执行内核
# - 插件通过 RegisterModel RPC 自注册到 WorkerComponent

# standalone 核心逻辑（仅包含应用管理，业务逻辑复用 dcp_master_core + dcp_worker_core）
add_library(dcp_standalone_core STATIC
    StandaloneApp.cpp
    WorkerComponentExecutor.cpp
)

target_include_directories(dcp_standalone_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_standalone_core
    PUBLIC
        dcp_common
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
        dcp_standalone_core
)
