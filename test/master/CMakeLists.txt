# Master 模块测试构建配置
# 测试 Master 配置、Worker 目录、路由作业、HTTP 和高可用场景。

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

dcp_add_gtest(dcp_master_config_test
    SOURCES unit/MasterConfigTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::config
)

dcp_add_gtest(dcp_master_channel_manager_test
    SOURCES unit/WorkerChannelPoolTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_worker_client_test
    SOURCES unit/WorkerClientTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_worker_instance_routing_test
    SOURCES integration/WorkerInstanceRoutingTest.cpp
    INCLUDES ${DCP_MASTER_WORKER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc dcp::protocol
)

dcp_add_gtest(dcp_master_worker_directory_test
    SOURCES unit/WorkerDirectoryTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_job_registry_test
    SOURCES unit/JobRegistryTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_worker_router_test
    SOURCES unit/WorkerRouterTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_job_manager_test
    SOURCES unit/JobManagerTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_worker_control_gateway_test
    SOURCES unit/WorkerControlGatewayTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_http_service_test
    SOURCES integration/MasterHttpServiceTest.cpp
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

dcp_add_gtest(dcp_master_worker_types_test
    SOURCES unit/WorkerTypesTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

message(STATUS "Master module tests configured:")
message(STATUS "  - dcp_master_config_test (unit)")
message(STATUS "  - dcp_master_channel_manager_test (unit)")
message(STATUS "  - dcp_master_worker_client_test (unit)")
message(STATUS "  - dcp_master_worker_instance_routing_test (integration)")
message(STATUS "  - dcp_master_worker_directory_test (unit)")
message(STATUS "  - dcp_master_job_registry_test (unit)")
message(STATUS "  - dcp_master_worker_router_test (unit)")
message(STATUS "  - dcp_master_job_manager_test (unit)")
message(STATUS "  - dcp_master_worker_control_gateway_test (unit)")
message(STATUS "  - dcp_master_ha_config_test (unit)")
message(STATUS "  - dcp_master_http_service_test (integration)")
message(STATUS "  - dcp_master_end_to_end_test (system)")
message(STATUS "  - dcp_master_ha_e2e_test (system)")
message(STATUS "  - dcp_master_worker_types_test (unit)")
