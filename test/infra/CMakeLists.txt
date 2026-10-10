# Common 模块测试构建配置
# 测试通用模块：协议和 YAML 基础读取






set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src
)

dcp_add_gtest(dcp_infra_uuid_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/identity/unit/UuidTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::identity
)

dcp_add_gtest(dcp_infra_yaml_reader_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/config/unit/YamlReaderTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::config
)

dcp_add_gtest(dcp_infra_endpoint_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/net/unit/EndpointTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::net
)

dcp_add_gtest(dcp_infra_log_config_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/log/unit/LogConfigTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::log dcp::config
)
