# Common 模块测试构建配置
# 测试通用模块：JobModel、AlgorithmRegistry、LocalJobExecutor

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
)

dcp_add_gtest(dcp_common_model_validation_test
    SOURCES unit/ModelValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_algorithm_registry_test
    SOURCES unit/AlgorithmRegistryTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_local_executor_test
    SOURCES unit/LocalJobExecutorTest.cpp
    INCLUDES
        ${DCP_COMMON_TEST_INCLUDES}
        ${PROJECT_SOURCE_DIR}/src/standalone
        ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_common dcp_standalone_core
)

dcp_add_gtest(dcp_common_rpc_executor_test
    SOURCES unit/RpcJobExecutorTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

dcp_add_gtest(dcp_common_config_loader_test
    SOURCES unit/ConfigLoaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_common
)

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_algorithm_registry_test (unit)")
message(STATUS "  - dcp_common_local_executor_test (unit)")
message(STATUS "  - dcp_common_rpc_executor_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")
