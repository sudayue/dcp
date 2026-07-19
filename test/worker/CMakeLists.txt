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

dcp_add_gtest(dcp_worker_scheduler_client_test
    SOURCES unit/WorkerSchedulerClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::protocol dcp_worker_core
)

dcp_add_gtest(dcp_worker_execution_service_test
    SOURCES unit/WorkerExecutionServiceImplTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::plugin_sdk dcp_worker_core
)

dcp_add_gtest(dcp_worker_component_test
    SOURCES unit/WorkerComponentTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::brpc dcp::plugin_sdk dcp::protocol dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_registry_test
    SOURCES unit/PluginRegistryTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core
)

dcp_add_gtest(dcp_worker_task_coordinator_test
    SOURCES unit/TaskCoordinatorTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::protocol dcp_worker_core
)

dcp_add_gtest(dcp_worker_plugin_metadata_store_test
    SOURCES unit/PluginMetadataStoreTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_core SQLite::SQLite3
)

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_config_test (unit)")
message(STATUS "  - dcp_worker_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_execution_service_test (unit)")
message(STATUS "  - dcp_worker_component_test (unit)")
