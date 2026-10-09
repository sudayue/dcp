# Common 模块测试构建配置
# 测试通用模块：协议和 YAML 基础读取

dcp_add_gtest(dcp_infra_task_invocation_client_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/protocol/unit/TaskInvocationClientTest.cpp
    LIBS dcp_execution_client dcp_protocol_task_v4 dcp::brpc dcp::identity)

dcp_add_gtest(dcp_infra_task_invocation_rpc_support_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/protocol/unit/TaskInvocationRpcSupportTest.cpp
    LIBS dcp_execution_client dcp_execution_codec dcp::brpc dcp::identity)

dcp_add_gtest(dcp_infra_producer_data_store_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/data/unit/ProducerDataStoreTest.cpp
    LIBS dcp_data_store dcp::identity)

dcp_add_gtest(dcp_infra_data_rpc_test
    MODULE infra LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/data/integration/DataRpcTest.cpp
    LIBS dcp_data_transport dcp::identity dcp::brpc)

dcp_add_gtest(dcp_infra_execution_v4_codec_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/protocol/unit/ExecutionV4CodecTest.cpp
    LIBS dcp_execution_codec dcp::identity
)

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





dcp_add_gtest(dcp_infra_json_object_text_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/json/unit/JsonObjectTextTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_json
)















dcp_add_gtest(dcp_infra_data_read_lease_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/data/unit/DataReadLeaseTest.cpp
    LIBS dcp_data_store dcp::identity
)


dcp_add_gtest(dcp_infra_execution_wire_contract_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/protocol/unit/ExecutionWireContractTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_execution_codec dcp_protocol_node_v4 dcp_protocol_plugin_v4)
