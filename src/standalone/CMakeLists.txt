# Standalone 模式：单进程，复用 MasterServiceImpl + LocalJobExecutor
#
# 统一架构：
# - 复用 MasterServiceImpl 的所有业务逻辑
# - 通过 LocalJobExecutor 实现本地执行
# - 无 RPC 开销，算法通过 PluginRuntimeDylib dlopen 加载

# standalone 核心逻辑（仅包含应用管理，业务逻辑复用 dcp_master_core）
add_library(dcp_standalone_core STATIC
    StandaloneApp.cpp
    ModelRegistry.cpp
    PluginRegService.cpp
    WorkerComponent.cpp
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
