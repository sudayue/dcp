# Worker 模块测试构建配置
# Worker 产品代码不依赖 dcp_master_core；仅跨模块集成测试因直接使用 MasterServiceImpl 例外。

set(DCP_WORKER_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/worker
    ${PROJECT_SOURCE_DIR}/test/common/integration
)

dcp_add_gtest(dcp_worker_scheduler_client_test
    SOURCES unit/WorkerSchedulerClientTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_common dcp_worker_core
)

dcp_add_gtest(dcp_worker_service_impl_test
    SOURCES unit/WorkerServiceImplTest.cpp
    INCLUDES ${DCP_WORKER_TEST_INCLUDES}
    LIBS dcp_common dcp_worker_core
)

dcp_add_gtest(dcp_worker_execution_test
    SOURCES integration/WorkerExecutionTest.cpp
    INCLUDES
        ${DCP_WORKER_TEST_INCLUDES}
        ${PROJECT_SOURCE_DIR}/src/master
    LIBS dcp_common dcp_worker_core dcp_master_core
)

add_custom_command(TARGET dcp_worker_execution_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_worker_execution_test>/config
)

if(TARGET dcp_bellhop_plugin AND TARGET dcp_PluginHost)
    dcp_add_gtest(dcp_worker_plugin_integration_test
        SOURCES integration/WorkerPluginIntegrationTest.cpp
        INCLUDES ${DCP_WORKER_TEST_INCLUDES}
        LIBS dcp_common dcp_worker_core
    )
    add_dependencies(dcp_worker_plugin_integration_test dcp_bellhop_plugin dcp_PluginHost)
    set_tests_properties(dcp_worker_plugin_integration_test PROPERTIES
        ENVIRONMENT "DCP_TEST_PLUGIN_BASE_DIR=${PROJECT_BINARY_DIR}/plugins/bellhop;DCP_TEST_PLUGIN_HOST_PATH=${PROJECT_BINARY_DIR}/bin/dcp_PluginHost"
    )
endif()

message(STATUS "Worker module tests configured:")
message(STATUS "  - dcp_worker_scheduler_client_test (unit)")
message(STATUS "  - dcp_worker_service_impl_test (unit)")
message(STATUS "  - dcp_worker_execution_test (integration)")
if(TARGET dcp_bellhop_plugin AND TARGET dcp_PluginHost)
    message(STATUS "  - dcp_worker_plugin_integration_test (integration)")
endif()
