# Standalone 模块测试构建配置
#
set(DCP_STANDALONE_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/standalone
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_standalone_config_test
    SOURCES unit/StandaloneConfigTest.cpp
    INCLUDES ${DCP_STANDALONE_TEST_INCLUDES}
    LIBS dcp_standalone_core dcp::config
)

dcp_add_gtest(dcp_standalone_worker_component_adapter_test
    SOURCES unit/WorkerComponentAdapterTest.cpp
    INCLUDES ${DCP_STANDALONE_TEST_INCLUDES}
    LIBS dcp_standalone_core dcp_worker_core dcp_master_core dcp::plugin_sdk
)

message(STATUS "Standalone module tests configured:")
message(STATUS "  - dcp_standalone_config_test (unit)")
message(STATUS "  - dcp_standalone_worker_component_adapter_test (unit)")
