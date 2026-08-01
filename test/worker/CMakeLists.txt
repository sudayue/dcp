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
    LIBS dcp_worker_core dcp::config
)

dcp_add_gtest(dcp_worker_master_control_client_test
    SOURCES unit/MasterControlClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::protocol dcp_worker_core
)

dcp_add_gtest(dcp_worker_task_service_test
    SOURCES unit/TaskServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::plugin_sdk dcp_worker_core
)

dcp_add_gtest(dcp_worker_task_executor_test
    SOURCES unit/TaskExecutorTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp::plugin_sdk dcp::protocol dcp_worker_core dcp::identity
)

dcp_add_gtest(dcp_worker_plugin_directory_test
    SOURCES unit/PluginDirectoryTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_client_test
    SOURCES unit/PluginClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp::plugin_sdk dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_service_test
    SOURCES unit/PluginServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp::plugin_sdk dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_registration_rpc_test
    SOURCES unit/PluginRegistrationRpcTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp::plugin_sdk dcp_worker_core
)

dcp_add_gtest(dcp_worker_task_coordinator_test
    SOURCES unit/TaskCoordinatorTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::protocol dcp_worker_core
)

dcp_add_gtest(dcp_worker_task_capacity_test
    SOURCES unit/TaskCapacityTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_snapshot_state_test
    SOURCES unit/SnapshotStateTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_snapshot_reporter_test
    SOURCES unit/SnapshotReporterTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_job_event_dispatcher_test
    SOURCES unit/JobEventDispatcherTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_app_lifecycle_test
    SOURCES unit/WorkerAppLifecycleTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_types_test
    SOURCES unit/PluginTypesTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_config_test (unit)")
message(STATUS "  - dcp_worker_master_control_client_test (unit)")
message(STATUS "  - dcp_worker_task_service_test (unit)")
message(STATUS "  - dcp_worker_task_executor_test (unit)")
message(STATUS "  - dcp_worker_plugin_directory_test (unit)")
message(STATUS "  - dcp_worker_plugin_client_test (unit)")
message(STATUS "  - dcp_worker_plugin_service_test (unit)")
message(STATUS "  - dcp_worker_plugin_registration_rpc_test (unit)")
message(STATUS "  - dcp_worker_task_coordinator_test (unit)")
message(STATUS "  - dcp_worker_task_capacity_test (unit)")
message(STATUS "  - dcp_worker_snapshot_state_test (unit)")
message(STATUS "  - dcp_worker_snapshot_reporter_test (unit)")
message(STATUS "  - dcp_worker_job_event_dispatcher_test (unit)")
message(STATUS "  - dcp_worker_app_lifecycle_test (unit)")
message(STATUS "  - dcp_worker_plugin_types_test (unit)")
