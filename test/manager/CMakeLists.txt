# Manager 模块测试构建配置
# 测试 Manager 模块：ManagerService, ManagerStore, RetryPolicy, LeaseManager

# ==================== 单元测试 ====================

# RetryPolicyTest - 重试策略单元测试
add_executable(dcp_manager_retry_policy_test
    unit/RetryPolicyTest.cpp
)

target_include_directories(dcp_manager_retry_policy_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_retry_policy_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_retry_policy_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_retry_policy_test COMMAND dcp_manager_retry_policy_test)

# LeaseManagerTest - 租约管理器单元测试
add_executable(dcp_manager_lease_manager_test
    unit/LeaseManagerTest.cpp
)

target_include_directories(dcp_manager_lease_manager_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_lease_manager_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_lease_manager_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_lease_manager_test COMMAND dcp_manager_lease_manager_test)

# InMemoryStoreTest - 内存存储单元测试
add_executable(dcp_manager_in_memory_store_test
    unit/InMemoryStoreTest.cpp
)

target_include_directories(dcp_manager_in_memory_store_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_in_memory_store_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_in_memory_store_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_in_memory_store_test COMMAND dcp_manager_in_memory_store_test)

# ManagerServiceTest - Manager 服务单元测试
add_executable(dcp_manager_service_test
    unit/ManagerServiceTest.cpp
)

target_include_directories(dcp_manager_service_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_service_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_service_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_service_test COMMAND dcp_manager_service_test)

# InMemoryStoreConcurrencyTest - 内存存储并发测试
add_executable(dcp_manager_in_memory_store_concurrency_test
    unit/InMemoryStoreConcurrencyTest.cpp
)

target_include_directories(dcp_manager_in_memory_store_concurrency_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_in_memory_store_concurrency_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_in_memory_store_concurrency_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_in_memory_store_concurrency_test COMMAND dcp_manager_in_memory_store_concurrency_test)

# ==================== 集成测试 ====================

# SchedulerWorkflowTest - 调度流程集成测试
add_executable(dcp_manager_scheduler_workflow_test
    integration/SchedulerWorkflowTest.cpp
)

target_include_directories(dcp_manager_scheduler_workflow_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_scheduler_workflow_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_scheduler_workflow_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_scheduler_workflow_test COMMAND dcp_manager_scheduler_workflow_test)

# CancelFlowTest - 取消作业流程集成测试
add_executable(dcp_manager_cancel_flow_test
    integration/CancelFlowTest.cpp
)

target_include_directories(dcp_manager_cancel_flow_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_cancel_flow_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_cancel_flow_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_cancel_flow_test COMMAND dcp_manager_cancel_flow_test)

# ManagerHttpServiceTest - HTTP 服务集成测试（从 http 模块合并）
add_executable(dcp_manager_http_service_test
    integration/ManagerHttpServiceTest.cpp
)

target_include_directories(dcp_manager_http_service_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_http_service_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_http_service_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_http_service_test COMMAND dcp_manager_http_service_test)

# RestfulRoutingTest - RESTful 路由测试（从 http 模块合并）
add_executable(dcp_manager_restful_routing_test
    integration/RestfulRoutingTest.cpp
)

target_include_directories(dcp_manager_restful_routing_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_manager_restful_routing_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_restful_routing_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_restful_routing_test COMMAND dcp_manager_restful_routing_test)

# ==================== 系统测试 ====================

# ManagerEndToEndTest - 端到端系统测试
add_executable(dcp_manager_end_to_end_test
    system/ManagerEndToEndTest.cpp
)

target_include_directories(dcp_manager_end_to_end_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_manager_end_to_end_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_end_to_end_test PRIVATE
    dcp_common
    dcp_manager_core
    dcp_worker_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_manager_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_manager_end_to_end_test>/config
)

add_test(NAME dcp_manager_end_to_end_test COMMAND dcp_manager_end_to_end_test)

# ==================== 高可用配置测试 ====================

# HighAvailabilityConfigTest - 高可用配置单元测试
add_executable(dcp_manager_ha_config_test
    unit/HighAvailabilityConfigTest.cpp
)

target_include_directories(dcp_manager_ha_config_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_manager_ha_config_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_ha_config_test PRIVATE
    dcp_common
    dcp_manager_core
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_ha_config_test COMMAND dcp_manager_ha_config_test)

# CircuitBreakerTest - 熔断器集成测试
add_executable(dcp_manager_circuit_breaker_test
    integration/CircuitBreakerTest.cpp
)

target_include_directories(dcp_manager_circuit_breaker_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_manager_circuit_breaker_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_circuit_breaker_test PRIVATE
    dcp_common
    dcp_manager_core
    dcp_worker_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_manager_circuit_breaker_test COMMAND dcp_manager_circuit_breaker_test)

# HighAvailabilityEndToEndTest - 高可用端到端测试
add_executable(dcp_manager_ha_e2e_test
    system/HighAvailabilityEndToEndTest.cpp
)

target_include_directories(dcp_manager_ha_e2e_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
    ${PROJECT_SOURCE_DIR}/src/worker
)

target_include_directories(dcp_manager_ha_e2e_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_manager_ha_e2e_test PRIVATE
    dcp_common
    dcp_manager_core
    dcp_worker_core
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_custom_command(TARGET dcp_manager_ha_e2e_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_manager_ha_e2e_test>/config
)

add_test(NAME dcp_manager_ha_e2e_test COMMAND dcp_manager_ha_e2e_test)

# ==================== 测试输出信息 ====================

message(STATUS "Manager module tests configured:")
message(STATUS "  - dcp_manager_retry_policy_test (unit)")
message(STATUS "  - dcp_manager_lease_manager_test (unit)")
message(STATUS "  - dcp_manager_in_memory_store_test (unit)")
message(STATUS "  - dcp_manager_service_test (unit)")
message(STATUS "  - dcp_manager_ha_config_test (unit)")
message(STATUS "  - dcp_manager_scheduler_workflow_test (integration)")
message(STATUS "  - dcp_manager_cancel_flow_test (integration)")
message(STATUS "  - dcp_manager_http_service_test (integration)")
message(STATUS "  - dcp_manager_restful_routing_test (integration)")
message(STATUS "  - dcp_manager_circuit_breaker_test (integration)")
message(STATUS "  - dcp_manager_end_to_end_test (system)")
message(STATUS "  - dcp_manager_ha_e2e_test (system)")
