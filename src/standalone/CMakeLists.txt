# Standalone 模式：单进程，复用 MasterServiceImpl + LocalJobExecutor
#
# 统一架构：
# - 复用 MasterServiceImpl 的所有业务逻辑
# - 通过 LocalJobExecutor 实现本地执行
# - 无 RPC 开销，算法直接在进程内执行

# standalone 核心逻辑（仅包含应用管理，业务逻辑复用 dcp_master_core）
add_library(dcp_standalone_core STATIC
    StandaloneApp.cpp
)

target_include_directories(dcp_standalone_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/master
        ${PROJECT_BINARY_DIR}/src/master
        ${PROJECT_BINARY_DIR}/src/master/proto
        ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main
        ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/include
)

# 链接依赖
target_link_libraries(dcp_standalone_core
    PUBLIC
        dcp_common
        dcp_master_core
        bellhop_core
        dcp::gflags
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
        dcp::gflags
)

# 链接 Bellhop 算法注册代码（静态注册）
target_sources(dcp_standalone PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopAlgorithm.cpp
)
