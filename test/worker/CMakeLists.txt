# Worker 模块测试构建配置
# 测试 Worker 模块：BellhopAdapter, WorkerSchedulerClient
# Worker 产品代码（dcp_worker_core）不再依赖 dcp_master_core。
# 仅跨模块集成测试（WorkerExecutionTest）因直接使用 MasterServiceImpl 而需要 dcp_master_core。

# ==================== 单元测试 ====================
# 注：Worker 执行逻辑通过 PluginRuntime 抽象进行单测

# WorkerSchedulerClientTest - Worker 调度客户端单元测试
add_executable(dcp_worker_scheduler_client_test
    unit/WorkerSchedulerClientTest.cpp
)

target_include_directories(dcp_worker_scheduler_client_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
)


target_link_libraries(dcp_worker_scheduler_client_test PRIVATE
    dcp_common
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_worker_scheduler_client_test COMMAND dcp_worker_scheduler_client_test)

# WorkerServiceImplTest - Worker 插件运行时调用单元测试
add_executable(dcp_worker_service_impl_test
    unit/WorkerServiceImplTest.cpp
)

target_include_directories(dcp_worker_service_impl_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
)


target_link_libraries(dcp_worker_service_impl_test PRIVATE
    dcp_common
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_worker_service_impl_test COMMAND dcp_worker_service_impl_test)

# ==================== 集成测试 ====================

# WorkerExecutionTest - Worker 执行流程集成测试
# 注：此测试直接使用 MasterServiceImpl，需要 dcp_master_core
add_executable(dcp_worker_execution_test
    integration/WorkerExecutionTest.cpp
)

target_include_directories(dcp_worker_execution_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/master
)


target_link_libraries(dcp_worker_execution_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

# 复制配置文件到测试输出目录
add_custom_command(TARGET dcp_worker_execution_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_execution_test>/config
)

add_test(NAME dcp_worker_execution_test COMMAND dcp_worker_execution_test)

if(TARGET dcp_bellhop_plugin AND TARGET dcp_PluginHost)
add_executable(dcp_worker_plugin_integration_test
    integration/WorkerPluginIntegrationTest.cpp
)

target_include_directories(dcp_worker_plugin_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
)


target_link_libraries(dcp_worker_plugin_integration_test PRIVATE
    dcp_common
    dcp_worker_core
    GTest::gtest
    GTest::gtest_main
)

add_dependencies(dcp_worker_plugin_integration_test dcp_bellhop_plugin dcp_PluginHost)

add_test(NAME dcp_worker_plugin_integration_test COMMAND dcp_worker_plugin_integration_test)

set_tests_properties(dcp_worker_plugin_integration_test PROPERTIES
    ENVIRONMENT "DCP_TEST_PLUGIN_BASE_DIR=${PROJECT_BINARY_DIR}/plugins/bellhop;DCP_TEST_PLUGIN_HOST_PATH=${PROJECT_BINARY_DIR}/bin/dcp_PluginHost"
)
endif()

# ==================== 测试输出信息 ====================

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_service_impl_test (unit)")
message(STATUS "  - dcp_worker_execution_test (integration)")
if(TARGET dcp_bellhop_plugin)
  message(STATUS "  - dcp_worker_plugin_integration_test (integration)")
endif()
