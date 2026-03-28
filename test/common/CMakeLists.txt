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

add_executable(dcp_common_plugin_runtime_manager_test
    unit/PluginRuntimeManagerTest.cpp
)

target_include_directories(dcp_common_plugin_runtime_manager_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_common_plugin_runtime_manager_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_common_plugin_runtime_manager_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_dependencies(dcp_common_plugin_runtime_manager_test dcp_plugin_bellhop)

add_test(NAME dcp_common_plugin_runtime_manager_test COMMAND dcp_common_plugin_runtime_manager_test)

set_tests_properties(dcp_common_plugin_runtime_manager_test PROPERTIES
    ENVIRONMENT "DCP_TEST_PLUGIN_PACKAGE_DIR=${PROJECT_BINARY_DIR}/plugins/bellhop"
)

# ==================== 测试输出信息 ====================

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
message(STATUS "  - dcp_common_plugin_runtime_manager_test (unit)")
