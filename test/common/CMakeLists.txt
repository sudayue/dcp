# Common 模块测试构建配置
# 测试通用模块：JobModel、RpcJobExecutor、ConfigLoader

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
)

dcp_add_gtest(dcp_common_model_validation_test
    SOURCES unit/ModelValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_rpc_executor_test
    SOURCES unit/RpcJobExecutorTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_plugin_route_protocol_test
    SOURCES unit/PluginRouteProtocolTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_config_loader_test
    SOURCES unit/ConfigLoaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_plugin_metrics_test
    SOURCES unit/PluginMetricsTest.cpp
    LIBS dcp_common
)

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_rpc_executor_test (unit)")
message(STATUS "  - dcp_common_plugin_route_protocol_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")
message(STATUS "  - dcp_common_plugin_metrics_test (unit)")
