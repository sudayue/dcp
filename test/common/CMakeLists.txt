# Common 模块测试构建配置
# 测试通用模块：协议和 YAML 基础读取

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
)

dcp_add_gtest(dcp_common_protocol_validation_test
    SOURCES unit/ProtocolValidationTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::protocol_validation dcp::identity
)

dcp_add_gtest(dcp_common_yaml_reader_test
    SOURCES unit/YamlReaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::config
)

dcp_add_gtest(dcp_common_endpoint_test
    SOURCES unit/EndpointTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::net
)

dcp_add_gtest(dcp_common_log_config_test
    SOURCES unit/LogConfigTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::log dcp::config
)

dcp_add_gtest(dcp_common_plugin_identity_test
    SOURCES unit/PluginIdentityTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::plugin_identity
)

dcp_add_gtest(dcp_common_execution_contract_test
    SOURCES unit/ExecutionContractTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_common_json_object_text_test
    SOURCES unit/JsonObjectTextTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_common_protocol_v2_contract_test
    SOURCES unit/ProtocolV2ContractTest.cpp
    LIBS
        dcp_protocol_common_v2
        dcp_protocol_master_v2
        dcp_protocol_worker_v2
        dcp_protocol_plugin_v2
)

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_protocol_validation_test (unit)")
message(STATUS "  - dcp_common_yaml_reader_test (unit)")
message(STATUS "  - dcp_common_log_config_test (unit)")
message(STATUS "  - dcp_common_endpoint_test (unit)")
message(STATUS "  - dcp_common_plugin_identity_test (unit)")
message(STATUS "  - dcp_common_execution_contract_test (unit)")
message(STATUS "  - dcp_common_json_object_text_test (unit)")
message(STATUS "  - dcp_common_protocol_v2_contract_test (unit)")
