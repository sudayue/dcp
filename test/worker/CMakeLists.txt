# Worker 模块测试构建配置
# Worker 产品代码和测试均不依赖 dcp_master_core。

set(DCP_WORKER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_worker_config_test
    SOURCES unit/WorkerConfigTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp::brpc dcp::config
)

dcp_add_gtest(dcp_worker_master_session_test
    SOURCES unit/MasterSessionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_execution_v2_rpc_test
    SOURCES unit/WorkerExecutionV2RpcTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_task_service_test
    SOURCES unit/TaskServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2 dcp::identity
)

dcp_add_gtest(dcp_worker_plugin_directory_test
    SOURCES unit/PluginDirectoryTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp::brpc
)

dcp_add_gtest(dcp_worker_plugin_registration_v2_rpc_test
    SOURCES unit/PluginRegistrationV2RpcTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_plugin_client_test
    SOURCES unit/PluginClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_plugin_service_test
    SOURCES unit/PluginServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_app_lifecycle_test
    SOURCES unit/WorkerAppLifecycleTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp_protocol_master_v2
)

dcp_add_gtest(dcp_worker_plugin_types_test
    SOURCES unit/PluginTypesTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_runtime dcp_worker_rpc dcp_worker_app dcp::brpc
)

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_config_test (unit)")
message(STATUS "  - dcp_worker_master_session_test (unit)")
message(STATUS "  - dcp_worker_execution_v2_rpc_test (unit)")
message(STATUS "  - dcp_worker_task_service_test (unit)")
message(STATUS "  - dcp_worker_plugin_directory_test (unit)")
message(STATUS "  - dcp_worker_plugin_registration_v2_rpc_test (unit)")
message(STATUS "  - dcp_worker_plugin_client_test (unit)")
message(STATUS "  - dcp_worker_plugin_service_test (unit)")
message(STATUS "  - dcp_worker_app_lifecycle_test (unit)")
message(STATUS "  - dcp_worker_plugin_types_test (unit)")

dcp_add_gtest(dcp_worker_core_test
    SOURCES unit/PluginCatalogTest.cpp unit/TaskAdmissionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/worker
    LIBS dcp_worker_core
)
