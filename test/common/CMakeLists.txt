# Common 模块测试构建配置
# 测试通用模块：JobModel、AlgorithmRegistry、LocalJobExecutor

# ==================== 单元测试 ====================

# ModelValidationTest - 模型验证单元测试
add_executable(dcp_common_model_validation_test
    unit/ModelValidationTest.cpp
)

target_include_directories(dcp_common_model_validation_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)


target_link_libraries(dcp_common_model_validation_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_model_validation_test COMMAND dcp_common_model_validation_test)

# 此测试依赖 dcp_bellhop_plugin 和 dcp_PluginHost，仅在插件被构建时可用
if(TARGET dcp_bellhop_plugin AND TARGET dcp_PluginHost)
  add_executable(dcp_common_plugin_runtime_manager_test
    unit/PluginRuntimeManagerTest.cpp
)

target_include_directories(dcp_common_plugin_runtime_manager_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
)


target_link_libraries(dcp_common_plugin_runtime_manager_test PRIVATE
    dcp_common
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_dependencies(dcp_common_plugin_runtime_manager_test dcp_bellhop_plugin dcp_PluginHost)

add_test(NAME dcp_common_plugin_runtime_manager_test COMMAND dcp_common_plugin_runtime_manager_test)

set_tests_properties(dcp_common_plugin_runtime_manager_test PROPERTIES
    ENVIRONMENT "DCP_TEST_PLUGIN_BASE_DIR=${PROJECT_BINARY_DIR}/plugins/bellhop;DCP_TEST_PLUGIN_HOST_PATH=${PROJECT_BINARY_DIR}/bin/dcp_PluginHost"
)
endif()

# AlgorithmRegistryTest - 算法注册表单元测试
add_executable(dcp_common_algorithm_registry_test
    unit/AlgorithmRegistryTest.cpp
)

target_include_directories(dcp_common_algorithm_registry_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_common_algorithm_registry_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_algorithm_registry_test COMMAND dcp_common_algorithm_registry_test)

# LocalJobExecutorTest - 本地执行器单元测试
add_executable(dcp_common_local_executor_test
    unit/LocalJobExecutorTest.cpp
)

target_include_directories(dcp_common_local_executor_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/standalone
)

target_link_libraries(dcp_common_local_executor_test PRIVATE
    dcp_common
    dcp_standalone_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_local_executor_test COMMAND dcp_common_local_executor_test)

# ==================== 测试输出信息 ====================

# RpcJobExecutorTest - RPC 执行器单元测试
add_executable(dcp_common_rpc_executor_test
    unit/RpcJobExecutorTest.cpp
)

target_include_directories(dcp_common_rpc_executor_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_common_rpc_executor_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_rpc_executor_test COMMAND dcp_common_rpc_executor_test)

# ConfigLoaderTest - 配置加载器单元测试
add_executable(dcp_common_config_loader_test
    unit/ConfigLoaderTest.cpp
)

target_include_directories(dcp_common_config_loader_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_common_config_loader_test PRIVATE
    dcp_common
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_common_config_loader_test COMMAND dcp_common_config_loader_test)

# ==================== 测试输出信息 ====================

message(STATUS "Common module tests configured:")
message(STATUS "  - dcp_common_model_validation_test (unit)")
if(TARGET dcp_bellhop_plugin AND TARGET dcp_PluginHost)
  message(STATUS "  - dcp_common_plugin_runtime_manager_test (unit)")
endif()
message(STATUS "  - dcp_common_algorithm_registry_test (unit)")
message(STATUS "  - dcp_common_local_executor_test (unit)")
message(STATUS "  - dcp_common_config_loader_test (unit)")
