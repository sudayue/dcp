dcp_add_gtest(dcp_platform_app_test
    SOURCES integration/PlatformAppTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_platform_app dcp_plugin_app dcp::httplib dcp::identity dcp::brpc
        nlohmann_json::nlohmann_json pthread
)
set_tests_properties(dcp_platform_app_test PROPERTIES TIMEOUT 45)

dcp_add_gtest(dcp_platform_task_tree_test
    SOURCES unit/TaskTreeTest.cpp
    LIBS dcp_platform_core
)

dcp_add_gtest(dcp_platform_config_test
    SOURCES unit/PlatformConfigTest.cpp
    LIBS dcp_platform_app dcp::config dcp::identity)

dcp_add_gtest(dcp_platform_execution_lifecycle_test
    SOURCES integration/PlatformExecutionLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
        ${PROJECT_SOURCE_DIR}/test/worker/unit
    LIBS dcp_platform_app dcp_platform_rpc dcp::execution_rpc_codec dcp::identity
        dcp_protocol_master_v3 dcp::brpc)
set_tests_properties(dcp_platform_execution_lifecycle_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_platform_combined_lifecycle_test
    SOURCES integration/PlatformCombinedLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_platform_app dcp::httplib)
