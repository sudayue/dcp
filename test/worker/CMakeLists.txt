# Worker 模块测试构建配置
# 测试 Worker 模块：BellhopAdapter, WorkerRuntime, BrpcSchedulerClient

# ==================== 单元测试 ====================

# BellhopAdapterTest - Bellhop 适配器单元测试
add_executable(dcp_worker_bellhop_adapter_test
    unit/BellhopAdapterTest.cpp
)

target_include_directories(dcp_worker_bellhop_adapter_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_worker_bellhop_adapter_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_bellhop_adapter_test PRIVATE
    dcp_common
    dcp_worker_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_worker_bellhop_adapter_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_bellhop_adapter_test>/config
)

add_test(NAME dcp_worker_bellhop_adapter_test COMMAND dcp_worker_bellhop_adapter_test)

# WorkerRuntimeTest - Worker 运行时单元测试
add_executable(dcp_worker_runtime_test
    unit/WorkerRuntimeTest.cpp
)

target_include_directories(dcp_worker_runtime_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_worker_runtime_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_runtime_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_manager_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_worker_runtime_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_runtime_test>/config
)

add_test(NAME dcp_worker_runtime_test COMMAND dcp_worker_runtime_test)

# BrpcSchedulerClientTest - brpc 调度客户端单元测试
add_executable(dcp_worker_brpc_scheduler_client_test
    unit/BrpcSchedulerClientTest.cpp
)

target_include_directories(dcp_worker_brpc_scheduler_client_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_worker_brpc_scheduler_client_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_brpc_scheduler_client_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_worker_brpc_scheduler_client_test COMMAND dcp_worker_brpc_scheduler_client_test)

# ==================== 集成测试 ====================

# WorkerExecutionTest - Worker 执行流程集成测试
add_executable(dcp_worker_execution_test
    integration/WorkerExecutionTest.cpp
)

target_include_directories(dcp_worker_execution_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_worker_execution_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_execution_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_manager_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_worker_execution_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_execution_test>/config
)

add_test(NAME dcp_worker_execution_test COMMAND dcp_worker_execution_test)

# ==================== 测试输出信息 ====================

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_bellhop_adapter_test (unit)")
message(STATUS "  - dcp_worker_runtime_test (unit)")
message(STATUS "  - dcp_worker_brpc_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_execution_test (integration)")
