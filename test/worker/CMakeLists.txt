# Worker 模块测试构建配置
# Worker 产品代码和测试均不依赖 dcp_platform_core。

set(DCP_WORKER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/platform/common
    ${PROJECT_SOURCE_DIR}/src/platform
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_worker_master_session_test
    SOURCES unit/MasterSessionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_platform_runtime dcp_protocol_node_v4 dcp::brpc
)

dcp_add_gtest(dcp_worker_node_session_test
    SOURCES unit/NodeSessionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::identity
)



dcp_add_gtest(dcp_worker_task_service_test
    SOURCES unit/TaskServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp_platform_rpc dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp::brpc dcp::identity
)

dcp_add_gtest(dcp_worker_plugin_directory_test
    SOURCES unit/PluginDirectoryTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp::brpc
)



dcp_add_gtest(dcp_worker_plugin_client_test
    SOURCES unit/PluginClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_rpc dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp::brpc
)

dcp_add_gtest(dcp_worker_plugin_service_test
    SOURCES unit/PluginServiceTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_platform_runtime dcp_platform_rpc dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp::brpc
)

dcp_add_gtest(dcp_worker_core_test
    SOURCES unit/TaskAdmissionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_core
)

dcp_add_gtest(dcp_worker_plugin_release_catalog_test
    SOURCES unit/PluginReleaseCatalogTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_core)

dcp_add_gtest(dcp_worker_plugin_execution_test
    SOURCES integration/PluginExecutionTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES} ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_rpc dcp_platform_runtime dcp_plugin_app dcp_plugin_rpc dcp_execution_v4_codec dcp::identity
         dcp::brpc pthread)
set_tests_properties(dcp_worker_plugin_execution_test PROPERTIES TIMEOUT 30)

set_tests_properties(dcp_worker_plugin_service_test PROPERTIES TIMEOUT 30)
