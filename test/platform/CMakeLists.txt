dcp_add_gtest(dcp_platform_app_test
    SOURCES integration/PlatformAppTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_platform_app dcp_plugin_app dcp::httplib dcp::identity dcp::brpc
        nlohmann_json::nlohmann_json pthread
)
set_tests_properties(dcp_platform_app_test PROPERTIES TIMEOUT 45)

dcp_add_gtest(dcp_platform_task_tree_test
    SOURCES unit/TaskTreeTest.cpp
    LIBS dcp_platform_core
)
dcp_add_gtest(dcp_platform_task_invocation_rpc_test
    SOURCES unit/TaskInvocationRpcTest.cpp
    LIBS dcp_platform_rpc dcp_platform_runtime dcp_execution_v4_codec dcp_task_client dcp::identity dcp::brpc)
set_tests_properties(dcp_platform_task_invocation_rpc_test PROPERTIES TIMEOUT 30)
dcp_add_gtest(dcp_platform_task_coordinator_test
    SOURCES unit/TaskCoordinatorTest.cpp
    LIBS dcp_platform_runtime dcp::identity)

dcp_add_gtest(dcp_platform_config_test
    SOURCES unit/PlatformConfigTest.cpp
    LIBS dcp_platform_app dcp::config dcp::identity)

dcp_add_gtest(dcp_platform_execution_lifecycle_test
    SOURCES integration/PlatformExecutionLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
        ${PROJECT_SOURCE_DIR}/test/worker/unit
    LIBS dcp_platform_app dcp_platform_rpc dcp_execution_v4_codec dcp::identity
        dcp_protocol_node_v4 dcp::brpc)
set_tests_properties(dcp_platform_execution_lifecycle_test PROPERTIES TIMEOUT 30)

# 开发验收 fixture 不安装，也不能成为正式平台或算法产品的依赖。
add_executable(dcp_m1_plugin_fixture system/M1PluginMain.cpp)
target_link_libraries(dcp_m1_plugin_fixture PRIVATE dcp_plugin_app dcp::config dcp::brpc
    OpenSSL::Crypto nlohmann_json::nlohmann_json dcp::warnings dcp::identity
    dcp_task_client dcp_execution_v4_codec dcp_protocol_node_v4 dcp_protocol_plugin_v4)
foreach(topology same_instance cross_plugin remote)
    dcp_add_script_test(NAME dcp_platform_data_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_m1_plugin_fixture> --probe $<TARGET_FILE:dcp_plugin_probe> --topology ${topology}
            --verify-data
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_probe MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_m1_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_m1_plugin_fixture> --probe $<TARGET_FILE:dcp_plugin_probe> --topology ${topology}
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_probe MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_cancellation_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_m1_plugin_fixture> --probe $<TARGET_FILE:dcp_plugin_probe> --topology ${topology}
            --verify-cancellation
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_probe MODULE platform LAYER system TIMEOUT 60)
    dcp_add_script_test(NAME dcp_platform_nested_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_m1_workflow.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_m1_plugin_fixture> --probe $<TARGET_FILE:dcp_plugin_probe> --topology ${topology}
            --verify-nested
        BUILD_TARGETS dcp_platform dcp_m1_plugin_fixture dcp_plugin_probe MODULE platform LAYER system TIMEOUT 60)
endforeach()

dcp_add_gtest(dcp_platform_combined_lifecycle_test
    SOURCES integration/PlatformCombinedLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_platform_app dcp::httplib)
