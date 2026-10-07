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
