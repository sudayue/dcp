# Common 模块测试构建配置
# 测试通用模块：IdGenerator, JobModel

# ==================== 单元测试 ====================

# IdGeneratorTest - ID 生成器单元测试
add_executable(dcp_common_id_generator_test
    unit/IdGeneratorTest.cpp
)

target_include_directories(dcp_common_id_generator_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_id_generator_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_id_generator_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_id_generator_test COMMAND dcp_common_id_generator_test)

# ModelValidationTest - 模型验证单元测试
add_executable(dcp_common_model_validation_test
    unit/ModelValidationTest.cpp
)

target_include_directories(dcp_common_model_validation_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_model_validation_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_model_validation_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_model_validation_test COMMAND dcp_common_model_validation_test)

# ShardPolicyTest -测试

# ShardPolicyTest - 分片策略单元测试
add_executable(dcp_common_shard_policy_test
    unit/ShardPolicyTest.cpp
)

target_include_directories(dcp_common_shard_policy_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/manager
)

target_include_directories(dcp_common_shard_policy_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_shard_policy_test PRIVATE
    dcp_common
    dcp_manager_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_shard_policy_test COMMAND dcp_common_shard_policy_test)

# ConfigLoaderTest - 配置加载器单元测试
add_executable(dcp_common_config_loader_test
    unit/ConfigLoaderTest.cpp
)

target_include_directories(dcp_common_config_loader_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_config_loader_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_config_loader_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_config_loader_test COMMAND dcp_common_config_loader_test)

# ==================== 测试输出信息 ====================

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_id_generator_test (unit)")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_shard_policy_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")