# Worker 模块测试构建配置
# Worker 产品代码不依赖 dcp_master_core；仅跨模块集成测试因直接使用 JobManager 例外。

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

dcp_add_gtest(dcp_worker_service_impl_test
    SOURCES unit/WorkerServiceImplTest.cpp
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

dcp_add_gtest(dcp_worker_execution_test
    SOURCES integration/WorkerExecutionTest.cpp
    INCLUDES
        ${DCP_WORKER_TEST_INCLUDES}
        ${PROJECT_SOURCE_DIR}/src/master
    LIBS dcp::protocol dcp_worker_core dcp_master_core
)

dcp_add_gtest(dcp_worker_distributed_plugin_routing_test
    SOURCES integration/DistributedPluginRoutingTest.cpp
    INCLUDES
        ${DCP_WORKER_TEST_INCLUDES}
        ${PROJECT_SOURCE_DIR}/src/master
    LIBS dcp::brpc dcp::plugin_sdk dcp::protocol dcp_worker_core dcp_master_core
)

add_custom_command(TARGET dcp_worker_execution_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_execution_test>/config
)

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_config_test (unit)")
message(STATUS "  - dcp_worker_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_service_impl_test (unit)")
message(STATUS "  - dcp_worker_component_test (unit)")
message(STATUS "  - dcp_worker_execution_test (integration)")
message(STATUS "  - dcp_worker_distributed_plugin_routing_test (integration)")
