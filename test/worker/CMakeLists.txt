# Worker 模块测试构建配置
# Worker 产品代码和测试均不依赖 dcp_platform_core。

set(DCP_WORKER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/platform/common
    ${PROJECT_SOURCE_DIR}/src/platform/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_worker_config_test
    SOURCES unit/WorkerConfigTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_worker_app dcp::config
)

dcp_add_gtest(dcp_worker_master_session_test
    SOURCES unit/MasterSessionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_platform_runtime dcp_protocol_master_v3 dcp::brpc
)



dcp_add_gtest(dcp_worker_task_service_test
    SOURCES unit/TaskServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp_platform_rpc dcp_protocol_plugin_v3 dcp::execution_rpc_codec dcp::brpc dcp::identity
)

dcp_add_gtest(dcp_worker_plugin_directory_test
    SOURCES unit/PluginDirectoryTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc
)



dcp_add_gtest(dcp_worker_plugin_client_test
    SOURCES unit/PluginClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_protocol_plugin_v3 dcp::execution_rpc_codec dcp::brpc
)

dcp_add_gtest(dcp_worker_plugin_service_test
    SOURCES unit/PluginServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp_platform_rpc dcp_protocol_plugin_v3 dcp::execution_rpc_codec dcp::brpc
)

dcp_add_gtest(dcp_worker_app_lifecycle_test
    SOURCES unit/WorkerAppLifecycleTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp::execution_rpc_codec dcp::identity dcp_worker_app dcp_platform_rpc dcp_protocol_master_v3 dcp::brpc
)















dcp_add_gtest(dcp_worker_core_test
    SOURCES unit/TaskAdmissionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform/worker
    LIBS dcp_platform_core
)

dcp_add_gtest(dcp_worker_plugin_release_catalog_test
    SOURCES unit/PluginReleaseCatalogTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform/worker
    LIBS dcp_platform_core)

dcp_add_gtest(dcp_worker_plugin_execution_test
    SOURCES integration/PluginExecutionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES} ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_rpc dcp_platform_runtime dcp_plugin_app dcp_plugin_rpc dcp::execution_rpc_codec dcp::identity
         dcp::brpc pthread)
set_tests_properties(dcp_worker_plugin_execution_test PROPERTIES TIMEOUT 30)

set_tests_properties(dcp_worker_plugin_service_test PROPERTIES TIMEOUT 30)
