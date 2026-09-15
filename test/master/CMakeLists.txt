# Master 模块测试构建配置
# 测试 Master 配置、Worker 状态权威、任务客户端、路由作业、HTTP 和高可用场景。

set(DCP_MASTER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
    ${PROJECT_SOURCE_DIR}/test/master
    ${PROJECT_SOURCE_DIR}/test/master/integration
)

set(DCP_MASTER_TEST_LIBS
    dcp_master_runtime dcp_master_rpc dcp_master_app dcp::brpc dcp::config SQLite::SQLite3
)

set(DCP_MASTER_WORKER_TEST_LIBS
    ${DCP_MASTER_TEST_LIBS}
    dcp_worker_runtime dcp_worker_rpc dcp_worker_app
)

dcp_add_gtest(dcp_master_config_test
    SOURCES unit/MasterConfigTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::config
)

dcp_add_gtest(dcp_master_worker_client_test
    SOURCES unit/WorkerClientTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp_protocol_worker_v2
)

dcp_add_gtest(dcp_master_worker_service_test
    SOURCES unit/WorkerServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_job_registry_test
    SOURCES unit/JobRegistryTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_job_executor_test
    SOURCES unit/JobExecutorTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_job_service_test
    SOURCES unit/JobServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_runtime_db_test
    SOURCES unit/RuntimeDbTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

dcp_add_gtest(dcp_master_control_v2_rpc_test
    SOURCES unit/MasterControlV2RpcTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::brpc dcp_protocol_master_v2 dcp_protocol_worker_v2
)

dcp_add_gtest(dcp_master_http_service_test
    SOURCES integration/MasterHttpServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_http_server_test
    SOURCES unit/HttpServerTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS} dcp::httplib
)

dcp_add_gtest(dcp_master_http_dependency_test
    SOURCES unit/HttpDependencyTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp::httplib
)

dcp_add_gtest(dcp_master_end_to_end_test
    SOURCES system/MasterEndToEndTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc
         nlohmann_json::nlohmann_json
)

add_custom_command(TARGET dcp_master_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_end_to_end_test>/config
)

dcp_add_gtest(dcp_master_ha_config_test
    SOURCES unit/HighAvailabilityConfigTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp::brpc
)

dcp_add_gtest(dcp_master_worker_types_test
    SOURCES unit/WorkerTypesTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_TEST_LIBS}
)

# 正式客户端和适配器的跨模块实例隔离合同。
dcp_add_gtest(dcp_master_execution_instance_test
    SOURCES integration/ExecutionInstanceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp_plugin_runtime dcp::brpc
)

dcp_add_gtest(dcp_master_execution_outcome_flow_test
    SOURCES integration/ExecutionOutcomeFlowTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS ${DCP_MASTER_WORKER_TEST_LIBS} dcp_plugin_runtime dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_core_test
    SOURCES unit/JobTableTest.cpp unit/WorkerDirectoryTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/master
    LIBS dcp_master_core
)
