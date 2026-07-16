# Common 模块测试构建配置
# 测试通用模块：JobModel、ConfigLoader

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
)

dcp_add_gtest(dcp_common_model_validation_test
    SOURCES unit/ModelValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::runtime_support
)

dcp_add_gtest(dcp_common_config_loader_test
    SOURCES unit/ConfigLoaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::config
)

dcp_add_gtest(dcp_common_plugin_metrics_test
    SOURCES unit/PluginMetricsTest.cpp
    LIBS dcp::runtime_support
)

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")
message(STATUS "  - dcp_common_plugin_metrics_test (unit)")
