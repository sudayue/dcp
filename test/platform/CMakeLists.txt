add_library(dcp_test_http_client STATIC ${PROJECT_SOURCE_DIR}/test/support/HttpClient.cpp)
target_include_directories(dcp_test_http_client PUBLIC ${PROJECT_SOURCE_DIR}/test/support)
target_compile_features(dcp_test_http_client PUBLIC cxx_std_17)
target_link_libraries(dcp_test_http_client PUBLIC dcp::brpc PRIVATE dcp::warnings)


# Platform 业务域测试构建配置
# 测试 Master 配置、Worker 状态权威、任务客户端、路由作业、HTTP 和高可用场景。

set(DCP_PLATFORM_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/platform
    ${PROJECT_SOURCE_DIR}/src/platform
    ${PROJECT_SOURCE_DIR}/test/support
    ${PROJECT_SOURCE_DIR}/test/support
)

dcp_add_gtest(dcp_platform_task_node_execution_client_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/unit/NodeExecutionClientTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_task_transport dcp_protocol_node_control dcp_protocol_node_execution dcp_protocol_plugin_registration_service dcp_execution_codec dcp::brpc
)

dcp_add_gtest(dcp_platform_node_service_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeServiceTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_node dcp_platform_projection dcp::brpc SQLite::SQLite3
)

dcp_add_gtest(dcp_platform_job_registry_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/job/unit/JobRegistryTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_job dcp::identity
)

dcp_add_gtest(dcp_platform_job_result_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/job/unit/JobResultTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_job dcp::identity
)

dcp_add_gtest(dcp_platform_job_executor_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/job/unit/JobExecutorTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_job
)

dcp_add_gtest(dcp_platform_job_service_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/job/unit/JobServiceTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_job dcp_platform_projection dcp::identity
)

dcp_add_gtest(dcp_platform_projection_runtime_db_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/projection/unit/RuntimeDbTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_projection dcp::brpc SQLite::SQLite3
)



dcp_add_gtest(dcp_platform_api_service_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/api/integration/PlatformHttpServiceTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_plugin_abi dcp_platform_application dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_plugin_application dcp::identity dcp_test_http_client dcp::brpc dcp::log nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_platform_api_route_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/api/unit/HttpRouteTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_api
)

dcp_add_gtest(dcp_platform_api_server_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/api/unit/HttpServerTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS nlohmann_json::nlohmann_json dcp_platform_api dcp_test_http_client
)
set_tests_properties(dcp_platform_api_server_test PROPERTIES TIMEOUT 90)

dcp_add_gtest(dcp_platform_api_sending_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/api/unit/HttpSendingTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS nlohmann_json::nlohmann_json dcp_platform_api dcp_test_http_client dcp::identity
)
set_tests_properties(dcp_platform_api_sending_test PROPERTIES TIMEOUT 90)

dcp_add_gtest(dcp_platform_api_dependency_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/api/unit/HttpDependencyTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_test_http_client
)

dcp_add_gtest(dcp_platform_application_end_to_end_test
    MODULE platform LAYER system
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/system/PlatformEndToEndTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_plugin_abi dcp_platform_application dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_plugin_application dcp::identity dcp_execution_codec dcp_protocol_node_control dcp_protocol_node_execution dcp_protocol_plugin_registration_service dcp_test_http_client dcp::brpc nlohmann_json::nlohmann_json SQLite::SQLite3
)

add_custom_command(TARGET dcp_platform_application_end_to_end_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${PROJECT_SOURCE_DIR}/config
    $<TARGET_FILE_DIR:dcp_platform_application_end_to_end_test>/config
)



dcp_add_gtest(dcp_platform_node_types_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeTypesTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_node_values
)

# 正式客户端和适配器的跨模块实例隔离合同。
dcp_add_gtest(dcp_platform_execution_instance_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/integration/ExecutionInstanceTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_plugin_abi nlohmann_json::nlohmann_json dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_plugin_application dcp_plugin_rpc dcp::brpc
)

dcp_add_gtest(dcp_platform_execution_outcome_flow_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/integration/ExecutionOutcomeFlowTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_plugin_abi dcp_platform_application dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_plugin_rpc dcp_plugin_registration_rpc dcp::identity dcp_test_http_client dcp_execution_codec dcp::brpc nlohmann_json::nlohmann_json
)

dcp_add_gtest(dcp_platform_job_values_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/job/unit/JobTableTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/test/support
    LIBS dcp_platform_job_values
)

dcp_add_gtest(dcp_platform_node_directory_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeDirectoryTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/test/support
    LIBS dcp_platform_node_values
)

dcp_add_gtest(dcp_platform_node_control_rpc_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeControlRpcTest.cpp
    INCLUDES ${DCP_PLATFORM_TEST_INCLUDES}
    LIBS dcp_platform_node_transport dcp_platform_node_client dcp_platform_projection dcp::identity dcp::brpc
)


set_tests_properties(dcp_platform_node_service_test PROPERTIES TIMEOUT 30)

# 故意不添加 brpc 的使用要求，检验生产 runtime 公共头依赖的实际传播。
dcp_add_gtest(dcp_platform_node_consumer_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/RuntimeConsumerTest.cpp
    LIBS dcp_platform_node
)


# 本机执行与节点会话测试

set(DCP_EXECUTION_TEST_INCLUDES
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/platform
    ${PROJECT_SOURCE_DIR}/test/support
)

dcp_add_gtest(dcp_platform_node_control_client_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeControlClientTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES}
    LIBS dcp_platform_node_client dcp_platform_node_session dcp_protocol_node_control dcp_platform_execution dcp::brpc
)

dcp_add_gtest(dcp_platform_node_session_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/node/unit/NodeSessionTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES}
    LIBS dcp_platform_node_session dcp_platform_node dcp_platform_execution dcp_platform_projection dcp::identity
)



dcp_add_gtest(dcp_platform_execution_service_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/NodeExecutionServiceTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES}
    LIBS dcp_platform_execution dcp_platform_execution_transport dcp_platform_execution_rpc_support dcp_execution_codec dcp_protocol_task_lifecycle dcp::identity
)

dcp_add_gtest(dcp_platform_execution_plugin_directory_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/PluginDirectoryTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES}
    LIBS dcp_platform_execution
)




dcp_add_gtest(dcp_platform_execution_plugin_service_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/PluginServiceTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES}
    LIBS dcp_platform_execution dcp_platform_execution_transport dcp_protocol_task_lifecycle dcp_execution_codec dcp::brpc
)

dcp_add_gtest(dcp_platform_execution_admission_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/ExecutionAdmissionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_execution_values
)

dcp_add_gtest(dcp_platform_execution_plugin_release_catalog_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/PluginCatalogTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_execution_values
)

dcp_add_gtest(dcp_platform_execution_plugin_execution_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/integration/PluginExecutionTest.cpp
    INCLUDES ${DCP_EXECUTION_TEST_INCLUDES} ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_abi nlohmann_json::nlohmann_json dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_plugin_application dcp_plugin_rpc dcp_execution_codec dcp::identity
         dcp::brpc pthread)
set_tests_properties(dcp_platform_execution_plugin_execution_test PROPERTIES TIMEOUT 30)

set_tests_properties(dcp_platform_execution_plugin_service_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_platform_application_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/integration/PlatformAppTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/support
    LIBS dcp_plugin_abi dcp_platform_application dcp_plugin_application dcp_test_http_client dcp::identity dcp::brpc
        dcp_plugin_registration_rpc dcp_protocol_task_lifecycle dcp_execution_codec nlohmann_json::nlohmann_json pthread
)
set_tests_properties(dcp_platform_application_test PROPERTIES TIMEOUT 45)

dcp_add_gtest(dcp_platform_task_tree_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/unit/TaskTreeTest.cpp
    LIBS dcp_platform_task_values
)
dcp_add_gtest(dcp_platform_execution_invocation_rpc_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/unit/PluginInvocationRpcTest.cpp
    LIBS dcp_plugin_rpc dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_execution_codec dcp_execution_client dcp::identity dcp::brpc)
set_tests_properties(dcp_platform_execution_invocation_rpc_test PROPERTIES TIMEOUT 30)
dcp_add_gtest(dcp_platform_task_coordinator_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/unit/TaskCoordinatorTest.cpp
    LIBS dcp_platform_task dcp::identity
)
dcp_add_gtest(dcp_platform_task_delivery_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/integration/TaskDeliveryTest.cpp
    LIBS dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_task_rpc_binding dcp_plugin_rpc dcp_protocol_task_lifecycle dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_platform_task_delivery_test PROPERTIES TIMEOUT 20)

dcp_add_gtest(dcp_platform_application_config_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/unit/PlatformConfigTest.cpp
    LIBS dcp_platform_application dcp::config dcp::identity)

dcp_add_gtest(dcp_platform_application_config_command_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/unit/PlatformConfigCommandTest.cpp
    LIBS dcp_platform_application dcp::config dcp::identity nlohmann_json::nlohmann_json)

dcp_add_gtest(dcp_platform_execution_lifecycle_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/integration/PlatformExecutionLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/support
        ${PROJECT_SOURCE_DIR}/test/support
    LIBS dcp_plugin_abi nlohmann_json::nlohmann_json dcp_platform_application dcp_platform_node_transport dcp_platform_task_transport dcp_platform_execution_transport dcp_platform_api dcp_plugin_application dcp_execution_codec dcp::identity
        dcp_protocol_node_control dcp_protocol_node_execution dcp_protocol_plugin_registration_service dcp::brpc)
set_tests_properties(dcp_platform_execution_lifecycle_test PROPERTIES TIMEOUT 30)

# 开发验收 fixture 不安装，也不能成为正式平台或算法产品的依赖。
add_executable(dcp_m1_plugin_fixture ${PROJECT_SOURCE_DIR}/test/platform/application/system/M1PluginMain.cpp)
target_link_libraries(dcp_m1_plugin_fixture PRIVATE dcp_plugin_application dcp::config dcp::brpc
    OpenSSL::Crypto nlohmann_json::nlohmann_json dcp::warnings dcp::identity
    dcp_execution_client dcp_execution_codec dcp_protocol_node_control dcp_protocol_node_execution dcp_protocol_plugin_registration_service dcp_protocol_task_lifecycle)
set(m1_abi_package "${CMAKE_CURRENT_BINARY_DIR}/m1-abi")
add_library(dcp_m1_abi_fixture MODULE application/system/M1PluginAbi.cpp)
target_link_libraries(dcp_m1_abi_fixture PRIVATE dcp_plugin_abi nlohmann_json::nlohmann_json dcp::warnings)
set_target_properties(dcp_m1_abi_fixture PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${m1_abi_package}")
file(GENERATE OUTPUT "${m1_abi_package}/plugin.json" CONTENT
    "{\"abi\":1,\"component\":\"m1\",\"arch\":\"${DCP_TARGET_ARCH}\",\"library\":\"$<TARGET_FILE_NAME:dcp_m1_abi_fixture>\",\"configuration\":\"defaults.json\"}\n")
file(GENERATE OUTPUT "${m1_abi_package}/defaults.json" CONTENT "{}\n")
foreach(topology same_instance cross_plugin remote combined_remote)
    dcp_add_script_test(NAME dcp_platform_data_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/platform/application/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_plugin_host>
            --plugin-package "${m1_abi_package}" --rejection-tool $<TARGET_FILE:dcp_m1_plugin_fixture> --topology ${topology}
            --verify-data
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_host dcp_m1_abi_fixture MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_m1_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/platform/application/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_plugin_host>
            --plugin-package "${m1_abi_package}" --rejection-tool $<TARGET_FILE:dcp_m1_plugin_fixture> --topology ${topology}
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_host dcp_m1_abi_fixture MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_cancellation_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/platform/application/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_plugin_host>
            --plugin-package "${m1_abi_package}" --rejection-tool $<TARGET_FILE:dcp_m1_plugin_fixture> --topology ${topology}
            --verify-cancellation
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_host dcp_m1_abi_fixture MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_nested_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/platform/application/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_plugin_host>
            --plugin-package "${m1_abi_package}" --rejection-tool $<TARGET_FILE:dcp_m1_plugin_fixture> --topology ${topology}
            --verify-nested
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_host dcp_m1_abi_fixture MODULE platform LAYER system TIMEOUT 60)
endforeach()

dcp_add_gtest(dcp_platform_application_combined_lifecycle_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/integration/PlatformCombinedLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/support
    LIBS dcp_platform_application dcp_test_http_client)

dcp_add_gtest(dcp_platform_task_control_rpc_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/integration/TaskControlRpcTest.cpp
    LIBS dcp_platform_task_transport dcp_execution_codec dcp::brpc dcp::identity)

dcp_add_gtest(dcp_platform_task_rpc_binding_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/integration/TaskRpcBindingTest.cpp
    LIBS dcp_execution_client dcp_platform_task_rpc_binding dcp_protocol_task_control dcp_plugin_rpc dcp::identity dcp::brpc)

dcp_add_gtest(dcp_platform_execution_wire_contract_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/execution/integration/ExecutionWireContractTest.cpp
    INCLUDES ${DCP_COMMON_TEST_INCLUDES}
    LIBS dcp_execution_codec dcp_protocol_node_control dcp_protocol_node_execution dcp_protocol_plugin_registration_service dcp_protocol_task_lifecycle dcp_protocol_task_execution dcp_protocol_workflow dcp_protocol_task_control)


dcp_add_gtest(dcp_platform_application_control_runtime_test
    MODULE platform LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/application/integration/ControlRuntimeTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_application dcp_platform_node_transport dcp_platform_task_transport
        dcp_platform_execution_transport dcp_platform_api dcp::identity dcp_test_http_client
        nlohmann_json::nlohmann_json)

dcp_add_gtest(dcp_platform_task_publication_test
    MODULE platform LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/platform/task/unit/TaskPublicationTest.cpp
    LIBS dcp_platform_task_transport dcp::identity)
