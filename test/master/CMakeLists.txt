# Master 模块测试构建配置
# 测试 MasterService、JobRuntime、调度流程和高可用场景。

set(DCP_MASTER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
    ${PROJECT_SOURCE_DIR}/test/master/integration
)

set(DCP_MASTER_WORKER_TEST_INCLUDES
    ${DCP_MASTER_TEST_INCLUDES}
    ${PROJECT_SOURCE_DIR}/src/worker
)

set(DCP_MASTER_TEST_LIBS
    dcp_master_core
)

set(DCP_MASTER_WORKER_TEST_LIBS
    ${DCP_MASTER_TEST_LIBS}
    dcp_worker_core
)

dcp_add_gtest(dcp_master_service_test
    SOURCES unit/MasterServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::protocol
)

dcp_add_gtest(dcp_master_job_runtime_test
    SOURCES unit/JobRuntimeTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::protocol
)

dcp_add_gtest(dcp_master_config_test
    SOURCES unit/MasterConfigTest.cpp unit/ModelValidationTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::config
)

dcp_add_gtest(dcp_master_channel_manager_test
    SOURCES unit/WorkerChannelPoolTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_remote_job_executor_test
    SOURCES unit/RemoteJobExecutorTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::plugin_sdk dcp::protocol
)

dcp_add_gtest(dcp_master_plugin_route_protocol_test
    SOURCES unit/PluginRouteProtocolTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::protocol dcp_master_http_protocol protobuf::libprotobuf
)

dcp_add_gtest(dcp_master_worker_plugin_directory_test
    SOURCES unit/WorkerDirectoryTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_route_job_coordinator_test
    SOURCES unit/RouteJobCoordinatorTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_scheduler_workflow_test
    SOURCES integration/SchedulerWorkflowTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::protocol
)

dcp_add_gtest(dcp_master_http_service_test
    SOURCES integration/MasterHttpServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_http_payload_migration_test
    SOURCES integration/MasterHttpPayloadMigrationTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_end_to_end_test
    SOURCES system/MasterEndToEndTest.cpp
    INCLUDES ${DCP_MASTER_WORKER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc dcp::protocol
         nlohmann_json::nlohmann_json
)

add_custom_command(TARGET dcp_master_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_end_to_end_test>/config
)

dcp_add_gtest(dcp_master_ha_config_test
    SOURCES unit/HighAvailabilityConfigTest.cpp
    INCLUDES ${DCP_MASTER_WORKER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc dcp::protocol
)

dcp_add_gtest(dcp_master_circuit_breaker_test
    SOURCES integration/CircuitBreakerTest.cpp
    INCLUDES ${DCP_MASTER_WORKER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc dcp::protocol
)

dcp_add_gtest(dcp_master_ha_e2e_test
    SOURCES system/HighAvailabilityEndToEndTest.cpp
    INCLUDES ${DCP_MASTER_WORKER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc dcp::protocol
         nlohmann_json::nlohmann_json
)

add_custom_command(TARGET dcp_master_ha_e2e_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_ha_e2e_test>/config
)

message(STATUS "Master module tests configured:")
message(STATUS "  - dcp_master_service_test (unit)")
message(STATUS "  - dcp_master_job_runtime_test (unit)")
message(STATUS "  - dcp_master_config_test (unit)")
message(STATUS "  - dcp_master_channel_manager_test (unit)")
message(STATUS "  - dcp_master_worker_plugin_directory_test (unit)")
message(STATUS "  - dcp_master_route_job_coordinator_test (unit)")
message(STATUS "  - dcp_master_ha_config_test (unit)")
message(STATUS "  - dcp_master_scheduler_workflow_test (integration)")
message(STATUS "  - dcp_master_http_service_test (integration)")
message(STATUS "  - dcp_master_http_payload_migration_test (integration)")
message(STATUS "  - dcp_master_circuit_breaker_test (integration)")
message(STATUS "  - dcp_master_end_to_end_test (system)")
message(STATUS "  - dcp_master_ha_e2e_test (system)")
