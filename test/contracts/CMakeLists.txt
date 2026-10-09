# 共享业务合同的正式值消费者。

dcp_add_gtest(dcp_contracts_execution_contract_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/ExecutionContractTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::execution_contract
)

dcp_add_gtest(dcp_contracts_plugin_descriptor_test
    MODULE contracts LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/contracts/unit/PluginDescriptorTest.cpp
    LIBS dcp::execution_contract
)
