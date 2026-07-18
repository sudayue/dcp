# Common 模块测试构建配置
# 测试通用模块：JobModel、ConfigLoader

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
)

dcp_add_gtest(dcp_common_model_validation_test
    SOURCES unit/ModelValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
)

dcp_add_gtest(dcp_common_config_loader_test
    SOURCES unit/ConfigLoaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::config
)

dcp_add_gtest(dcp_common_protocol_validation_test
    SOURCES unit/ProtocolValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::protocol_validation
)

dcp_add_gtest(dcp_common_operation_status_test
    SOURCES unit/OperationStatusTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::protocol
)

dcp_add_gtest(dcp_common_yaml_reader_test
    SOURCES unit/YamlReaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::config
)

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")
message(STATUS "  - dcp_common_protocol_validation_test (unit)")
message(STATUS "  - dcp_common_operation_status_test (unit)")
message(STATUS "  - dcp_common_yaml_reader_test (unit)")
