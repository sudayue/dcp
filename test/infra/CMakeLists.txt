# Common 模块测试构建配置
# 测试通用模块：协议和 YAML 基础读取

dcp_add_gtest(dcp_infra_process_identity_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/process/unit/ProcessIdentityTest.cpp
    LIBS dcp::process_identity)

dcp_add_gtest(dcp_infra_payload_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/payload/unit/PayloadTest.cpp
    LIBS dcp::payload dcp::identity)

dcp_add_gtest(dcp_infra_memory_budget_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/memory/unit/MemoryBudgetTest.cpp
    LIBS dcp::memory)

dcp_add_gtest(dcp_infra_process_memory_boundary_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/memory/unit/ProcessMemoryBoundaryTest.cpp
    LIBS dcp::memory)

dcp_add_gtest(dcp_infra_file_descriptor_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/file/unit/UniqueFileDescriptorTest.cpp
    LIBS dcp::file)
dcp_add_gtest(dcp_infra_sha256_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/crypto/unit/Sha256Test.cpp
    LIBS dcp::crypto)
dcp_add_gtest(dcp_infra_log_macro_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/log/unit/LogMacroTest.cpp
    LIBS dcp::log)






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

dcp_add_gtest(dcp_infra_file_store_test
    MODULE infra LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/infra/storage/unit/FileStoreTest.cpp
    LIBS dcp::storage dcp::identity)
