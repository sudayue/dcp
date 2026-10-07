# Master 模块测试构建配置
# 测试 Master 配置、Worker 状态权威、任务客户端、路由作业、HTTP 和高可用场景。

set(DCP_MASTER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/platform/common
    ${PROJECT_SOURCE_DIR}/src/platform/master
    ${PROJECT_SOURCE_DIR}/src/platform/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
    ${PROJECT_SOURCE_DIR}/test/master
    ${PROJECT_SOURCE_DIR}/test/master/integration
)

dcp_add_gtest(dcp_master_config_test
    SOURCES unit/MasterConfigTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_master_app dcp::config
)

dcp_add_gtest(dcp_master_worker_client_test
    SOURCES unit/WorkerClientTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_protocol_worker_v3 dcp::execution_rpc_codec dcp::brpc
)

dcp_add_gtest(dcp_master_worker_service_test
    SOURCES unit/WorkerServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc SQLite::SQLite3
)

dcp_add_gtest(dcp_master_job_registry_test
    SOURCES unit/JobRegistryTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc dcp::identity
)

dcp_add_gtest(dcp_master_job_executor_test
    SOURCES unit/JobExecutorTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime
)

dcp_add_gtest(dcp_master_job_service_test
    SOURCES unit/JobServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc dcp::identity
)

dcp_add_gtest(dcp_master_runtime_db_test
    SOURCES unit/RuntimeDbTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc SQLite::SQLite3
)



dcp_add_gtest(dcp_master_http_service_test
    SOURCES integration/MasterHttpServiceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_master_app dcp_platform_rpc dcp_platform_runtime dcp_worker_app dcp_plugin_app dcp::identity dcp::httplib dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_http_server_test
    SOURCES unit/HttpServerTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp::httplib
)

dcp_add_gtest(dcp_master_http_dependency_test
    SOURCES unit/HttpDependencyTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp::httplib
)

dcp_add_gtest(dcp_master_end_to_end_test
    SOURCES system/MasterEndToEndTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_master_app dcp_platform_rpc dcp::identity dcp::execution_rpc_codec dcp_protocol_worker_v3 dcp::httplib dcp::brpc nlohmann_json::nlohmann_json SQLite::SQLite3
)

add_custom_command(TARGET dcp_master_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_master_end_to_end_test>/config
)



dcp_add_gtest(dcp_master_worker_types_test
    SOURCES unit/WorkerTypesTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_core
)

# 正式客户端和适配器的跨模块实例隔离合同。
dcp_add_gtest(dcp_master_execution_instance_test
    SOURCES integration/ExecutionInstanceTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_platform_rpc dcp_platform_runtime dcp_plugin_rpc dcp::brpc
)

dcp_add_gtest(dcp_master_execution_outcome_flow_test
    SOURCES integration/ExecutionOutcomeFlowTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_master_app dcp_platform_rpc dcp_platform_runtime dcp_worker_app dcp_plugin_rpc dcp::identity dcp::httplib dcp::execution_rpc_codec dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_master_core_test
    SOURCES unit/JobTableTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform/master ${PROJECT_SOURCE_DIR}/test/master
    LIBS dcp_platform_core
)

dcp_add_gtest(dcp_master_worker_release_directory_test
    SOURCES unit/WorkerReleaseDirectoryTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform/master ${PROJECT_SOURCE_DIR}/test/master
    LIBS dcp_platform_core)

dcp_add_gtest(dcp_master_control_rpc_test
    SOURCES unit/MasterControlRpcTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_platform_runtime dcp::execution_rpc_codec dcp_protocol_worker_v3 dcp::identity dcp::brpc)

dcp_add_gtest(dcp_master_job_result_store_test
    SOURCES unit/JobResultStoreTest.cpp
    INCLUDES ${DCP_MASTER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::identity)

set_tests_properties(dcp_master_worker_service_test PROPERTIES TIMEOUT 30)

# 故意不添加 brpc 的使用要求，检验生产 runtime 公共头依赖的实际传播。
dcp_add_gtest(dcp_master_runtime_consumer_test
    SOURCES unit/RuntimeConsumerTest.cpp
    LIBS dcp_platform_runtime)


# 故障只注入手写存储对象调用的 libc 边界，检验慢盘下元数据及期限行为。
target_link_options(dcp_master_job_registry_test PRIVATE
    -Wl,--wrap=fstatvfs -Wl,--wrap=unlinkat -Wl,--wrap=fsync)
