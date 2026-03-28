# Worker 模块测试构建配置
# 测试 Worker 模块：BellhopAdapter, WorkerSchedulerClient

# ==================== 单元测试 ====================
# 注：Worker 执行逻辑通过 PluginRuntime 抽象进行单测

# WorkerSchedulerClientTest - Worker 调度客户端单元测试
add_executable(dcp_worker_scheduler_client_test
    unit/WorkerSchedulerClientTest.cpp
)

target_include_directories(dcp_worker_scheduler_client_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_worker_scheduler_client_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_scheduler_client_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_master_core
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
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_worker_service_impl_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_service_impl_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_worker_service_impl_test COMMAND dcp_worker_service_impl_test)

# ==================== 集成测试 ====================

# WorkerExecutionTest - Worker 执行流程集成测试
add_executable(dcp_worker_execution_test
    integration/WorkerExecutionTest.cpp
)

target_include_directories(dcp_worker_execution_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_worker_execution_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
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

add_executable(dcp_worker_plugin_integration_test
    integration/WorkerPluginIntegrationTest.cpp
)

target_include_directories(dcp_worker_plugin_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_worker_plugin_integration_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_worker_plugin_integration_test PRIVATE
    dcp_common
    dcp_worker_core
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_dependencies(dcp_worker_plugin_integration_test dcp_plugin_bellhop)

add_test(NAME dcp_worker_plugin_integration_test COMMAND dcp_worker_plugin_integration_test)

set_tests_properties(dcp_worker_plugin_integration_test PROPERTIES
    ENVIRONMENT "DCP_TEST_PLUGIN_PACKAGE_DIR=${PROJECT_BINARY_DIR}/plugins/bellhop"
)

# ==================== 测试输出信息 ====================

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_service_impl_test (unit)")
message(STATUS "  - dcp_worker_execution_test (integration)")
message(STATUS "  - dcp_worker_plugin_integration_test (integration)")
