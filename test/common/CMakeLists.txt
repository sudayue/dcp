# Common 模块测试构建配置
# 测试通用模块：协议和 YAML 基础读取

dcp_add_gtest(dcp_common_producer_data_store_test
    SOURCES unit/ProducerDataStoreTest.cpp
    LIBS dcp_data_runtime dcp::identity)

dcp_add_gtest(dcp_common_data_rpc_test
    SOURCES integration/DataRpcTest.cpp
    LIBS dcp_data_rpc dcp::identity dcp::brpc)

dcp_add_gtest(dcp_common_execution_v4_codec_test
    SOURCES unit/ExecutionV4CodecTest.cpp
    LIBS dcp_execution_v4_codec dcp::identity
)

set(DCP_COMMON_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/platform/common
)

dcp_add_gtest(dcp_common_uuid_test
    SOURCES unit/UuidTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp::identity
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



dcp_add_gtest(dcp_common_execution_contract_test
    SOURCES unit/ExecutionContractTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_common_json_object_text_test
    SOURCES unit/JsonObjectTextTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS nlohmann_json::nlohmann_json
)













dcp_add_gtest(dcp_common_plugin_descriptor_test
    SOURCES unit/PluginDescriptorTest.cpp
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_common_data_read_lease_test
    SOURCES unit/DataReadLeaseTest.cpp
    LIBS dcp_data_runtime dcp::identity
)


dcp_add_gtest(dcp_common_execution_wire_contract_test
    SOURCES unit/ExecutionWireContractTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_execution_v4_codec dcp_protocol_node_v4 dcp_protocol_plugin_v4)
