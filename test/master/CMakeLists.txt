# Master 模块测试构建配置
# 测试 Master 模块：MasterService, JobRuntime
#
# 架构说明：
# - JobRuntime 统一管理 Job/Task/Worker 的运行时状态
# - 任务分发内联在 MasterService 中，通过 bthread 同步 RPC 调用 Worker
# - 传输可靠性由 brpc Channel 的 timeout/retry/circuit_breaker 保证

# ==================== 单元测试 ====================

# MasterServiceTest - Master 服务单元测试
add_executable(dcp_master_service_test
    unit/MasterServiceTest.cpp
)

target_include_directories(dcp_master_service_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_service_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_service_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_service_test COMMAND dcp_master_service_test)

# JobRuntimeTest - 作业运行时单元测试
add_executable(dcp_master_job_runtime_test
    unit/JobRuntimeTest.cpp
)

target_include_directories(dcp_master_job_runtime_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_job_runtime_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_job_runtime_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_job_runtime_test COMMAND dcp_master_job_runtime_test)

# AlgorithmRegistryTest - 算法元数据注册表单元测试
add_executable(dcp_master_algorithm_registry_test
    unit/AlgorithmRegistryTest.cpp
)

target_include_directories(dcp_master_algorithm_registry_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_algorithm_registry_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_algorithm_registry_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_algorithm_registry_test COMMAND dcp_master_algorithm_registry_test)

# ==================== 集成测试 ====================

# SchedulerWorkflowTest - 调度流程集成测试
add_executable(dcp_master_scheduler_workflow_test
    integration/SchedulerWorkflowTest.cpp
)

target_include_directories(dcp_master_scheduler_workflow_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_scheduler_workflow_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_scheduler_workflow_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_scheduler_workflow_test COMMAND dcp_master_scheduler_workflow_test)

# CancelFlowTest - 取消作业流程集成测试
add_executable(dcp_master_cancel_flow_test
    integration/CancelFlowTest.cpp
)

target_include_directories(dcp_master_cancel_flow_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_cancel_flow_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_cancel_flow_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_cancel_flow_test COMMAND dcp_master_cancel_flow_test)

# MasterHttpServiceTest - HTTP 服务集成测试（从 http 模块合并）
add_executable(dcp_master_http_service_test
    integration/MasterHttpServiceTest.cpp
)

target_include_directories(dcp_master_http_service_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_http_service_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_http_service_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_http_service_test COMMAND dcp_master_http_service_test)

# RestfulRoutingTest - RESTful 路由测试（从 http 模块合并）
add_executable(dcp_master_restful_routing_test
    integration/RestfulRoutingTest.cpp
)

target_include_directories(dcp_master_restful_routing_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_master_restful_routing_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_restful_routing_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_restful_routing_test COMMAND dcp_master_restful_routing_test)

# ==================== 系统测试 ====================

# MasterEndToEndTest - 端到端系统测试
add_executable(dcp_master_end_to_end_test
    system/MasterEndToEndTest.cpp
)

target_include_directories(dcp_master_end_to_end_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_master_end_to_end_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_end_to_end_test PRIVATE
    dcp_common
    dcp_master_core
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_master_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_end_to_end_test>/config
)

add_test(NAME dcp_master_end_to_end_test COMMAND dcp_master_end_to_end_test)

# ==================== 高可用配置测试 ====================

# HighAvailabilityConfigTest - 高可用配置单元测试
add_executable(dcp_master_ha_config_test
    unit/HighAvailabilityConfigTest.cpp
)

target_include_directories(dcp_master_ha_config_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_master_ha_config_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_ha_config_test PRIVATE
    dcp_common
    dcp_master_core
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_ha_config_test COMMAND dcp_master_ha_config_test)

# CircuitBreakerTest - 熔断器集成测试
add_executable(dcp_master_circuit_breaker_test
    integration/CircuitBreakerTest.cpp
)

target_include_directories(dcp_master_circuit_breaker_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_master_circuit_breaker_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_circuit_breaker_test PRIVATE
    dcp_common
    dcp_master_core
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_master_circuit_breaker_test COMMAND dcp_master_circuit_breaker_test)

# HighAvailabilityEndToEndTest - 高可用端到端测试
add_executable(dcp_master_ha_e2e_test
    system/HighAvailabilityEndToEndTest.cpp
)

target_include_directories(dcp_master_ha_e2e_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_master_ha_e2e_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_master_ha_e2e_test PRIVATE
    dcp_common
    dcp_master_core
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_custom_command(TARGET dcp_master_ha_e2e_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_ha_e2e_test>/config
)

add_test(NAME dcp_master_ha_e2e_test COMMAND dcp_master_ha_e2e_test)

# ==================== 测试输出信息 ====================

message(STATUS "Master module tests configured:")
message(STATUS "  - dcp_master_service_test (unit)")
message(STATUS "  - dcp_master_job_runtime_test (unit)")
message(STATUS "  - dcp_master_algorithm_registry_test (unit)")
message(STATUS "  - dcp_master_ha_config_test (unit)")
message(STATUS "  - dcp_master_scheduler_workflow_test (integration)")
message(STATUS "  - dcp_master_cancel_flow_test (integration)")
message(STATUS "  - dcp_master_http_service_test (integration)")
message(STATUS "  - dcp_master_restful_routing_test (integration)")
message(STATUS "  - dcp_master_circuit_breaker_test (integration)")
message(STATUS "  - dcp_master_end_to_end_test (system)")
message(STATUS "  - dcp_master_ha_e2e_test (system)")
