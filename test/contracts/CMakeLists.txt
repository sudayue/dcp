# 共享业务合同的正式值消费者。

dcp_add_gtest(dcp_contracts_plugin_id_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/PluginIdTest.cpp
    LIBS dcp::execution_contract)

dcp_add_gtest(dcp_contracts_execution_contract_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/ExecutionContractTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_contracts_plugin_contract_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/PluginContractTest.cpp
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_contracts_payload_contract_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/PayloadContractTest.cpp
    LIBS dcp::execution_contract
)
