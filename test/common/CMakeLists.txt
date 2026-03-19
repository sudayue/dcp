# Common 模块测试构建配置
# 测试通用模块：JobModel

# ==================== 单元测试 ====================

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

# GenericShardProcessorTest - 通用分片处理器单元测试
add_executable(dcp_common_generic_shard_processor_test
    unit/GenericShardProcessorTest.cpp
)

target_include_directories(dcp_common_generic_shard_processor_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_common_generic_shard_processor_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_generic_shard_processor_test PRIVATE
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_generic_shard_processor_test COMMAND dcp_common_generic_shard_processor_test)

# PluginLoaderTest - 插件加载器单元测试
add_executable(dcp_common_plugin_loader_test
    unit/PluginLoaderTest.cpp
)

target_include_directories(dcp_common_plugin_loader_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_plugin_loader_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_plugin_loader_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_plugin_loader_test COMMAND dcp_common_plugin_loader_test)

# ResultMergerTest - 分片聚合策略单元测试
add_executable(dcp_common_result_merger_test
    unit/ResultMergerTest.cpp
)

target_include_directories(dcp_common_result_merger_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_result_merger_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_result_merger_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_result_merger_test COMMAND dcp_common_result_merger_test)

# AlgorithmRegistryTest - 算法元数据注册表单元测试
add_executable(dcp_common_algorithm_registry_test
    unit/AlgorithmRegistryTest.cpp
)

target_include_directories(dcp_common_algorithm_registry_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_algorithm_registry_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_algorithm_registry_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_algorithm_registry_test COMMAND dcp_common_algorithm_registry_test)

# ==================== 测试输出信息 ====================

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_generic_shard_processor_test (unit)")
message(STATUS "  - dcp_common_plugin_loader_test (unit)")
message(STATUS "  - dcp_common_result_merger_test (unit)")
message(STATUS "  - dcp_common_algorithm_registry_test (unit)")