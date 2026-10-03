# Standalone 模块测试构建配置
#
set(DCP_STANDALONE_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/platform/common
    ${PROJECT_SOURCE_DIR}/src/platform/master
    ${PROJECT_SOURCE_DIR}/src/platform/worker
    ${PROJECT_SOURCE_DIR}/src/platform/standalone
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_standalone_config_test
    SOURCES unit/StandaloneConfigTest.cpp
    INCLUDES ${DCP_STANDALONE_TEST_INCLUDES}
    LIBS dcp_standalone_core dcp::config SQLite::SQLite3
)

dcp_add_gtest(dcp_standalone_app_lifecycle_test
    SOURCES unit/StandaloneAppLifecycleTest.cpp
    INCLUDES ${DCP_STANDALONE_TEST_INCLUDES}
    LIBS dcp_standalone_core dcp::config SQLite::SQLite3 dcp::httplib
)

message(STATUS "Standalone module tests configured:")
message(STATUS "  - dcp_standalone_config_test (unit)")
message(STATUS "  - dcp_standalone_app_lifecycle_test (unit)")
