find_package(Threads REQUIRED)

dcp_add_gtest(dcp_plugin_runtime_test
    MODULE plugin_framework LAYER unit
    SOURCES unit/PluginRuntimeTest.cpp
    LIBS dcp_plugin_runtime dcp::identity)
set_tests_properties(dcp_plugin_runtime_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_identity_resolver_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/PluginIdentityResolverTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_identity_resolver SQLite::SQLite3 dcp::identity
)

target_compile_definitions(dcp_plugin_identity_resolver_test PRIVATE
    DCP_PLUGIN_SCHEMA_PATH="${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql"
)

dcp_add_gtest(dcp_plugin_execution_runtime_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/ExecutionRuntimeTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_runtime dcp_plugin_registration pthread
)

set_tests_properties(dcp_plugin_execution_runtime_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_child_calls_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/ChildCallsTest.cpp
    LIBS dcp_plugin_runtime dcp_plugin_registration pthread
)
set_tests_properties(dcp_plugin_child_calls_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_runtime_rpc_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/PluginRuntimeRpcTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_rpc dcp_plugin_registration_rpc dcp_execution_codec dcp::identity dcp::brpc pthread
)
set_tests_properties(dcp_plugin_runtime_rpc_test PROPERTIES TIMEOUT 30)



dcp_add_gtest(dcp_plugin_host_lifecycle_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/PluginHostLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_application dcp_plugin_rpc dcp_execution_codec dcp_protocol_plugin_registration_service
         dcp_plugin_abi nlohmann_json::nlohmann_json dcp::brpc dcp::config pthread
)
set_tests_properties(dcp_plugin_host_lifecycle_test PROPERTIES TIMEOUT 30)













# ===== 集成测试 =====








dcp_add_gtest(dcp_plugin_registration_session_test
    MODULE plugin_framework LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/integration/RegistrationSessionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_registration dcp_plugin_registration_rpc dcp_protocol_plugin_registration_service dcp::brpc
)
set_tests_properties(dcp_plugin_registration_session_test PROPERTIES TIMEOUT 30)
dcp_add_gtest(dcp_plugin_task_delivery_test
    MODULE plugin_framework LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/PluginTaskDeliveryTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_plugin_rpc dcp_execution_client dcp_execution_codec dcp_protocol_plugin_registration_service dcp::identity dcp::brpc pthread)
set_tests_properties(dcp_plugin_task_delivery_test PROPERTIES TIMEOUT 40)

dcp_add_gtest(dcp_plugin_registration_client_test
    MODULE plugin_framework LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/integration/PluginRegistrationClientTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_rpc dcp_plugin_registration_rpc dcp_protocol_plugin_registration_service dcp::brpc pthread
)
set_tests_properties(dcp_plugin_registration_client_test PROPERTIES TIMEOUT 30)





















dcp_add_gtest(dcp_plugin_process_options_test
    MODULE plugin_framework LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/framework/unit/PluginProcessOptionsTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_application dcp::config dcp::identity)

dcp_add_gtest(dcp_plugin_input_snapshot_writer_test
    MODULE plugin_framework LAYER integration
    SOURCES integration/InputSnapshotWriterTest.cpp
    LIBS dcp_plugin_input_snapshot dcp::log Threads::Threads)

dcp_add_gtest(dcp_plugin_instance_setup_test
    MODULE plugin_framework LAYER unit
    SOURCES unit/PluginInstanceSetupTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_application)

if(DCP_BUILD_PLATFORM)
dcp_add_gtest(dcp_plugin_unified_execution_test
    MODULE plugin_framework LAYER integration
    SOURCES integration/UnifiedExecutionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test/support ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_platform_application dcp_plugin_application dcp_plugin_abi dcp_test_http_client dcp::identity dcp::brpc nlohmann_json::nlohmann_json pthread)
set_tests_properties(dcp_plugin_unified_execution_test PROPERTIES TIMEOUT 60)

endif()

function(dcp_add_abi_fixture name variant)
    add_library(dcp_abi_fixture_${name} MODULE unit/PluginAbiFixture.cpp)
    target_compile_features(dcp_abi_fixture_${name} PRIVATE cxx_std_17)
    target_compile_definitions(dcp_abi_fixture_${name} PRIVATE DCP_TEST_ABI_VARIANT=${variant})
    target_link_libraries(dcp_abi_fixture_${name} PRIVATE dcp_plugin_abi dcp::warnings)
endfunction()
dcp_add_abi_fixture(no_entry 0)
dcp_add_abi_fixture(baseline 1)
dcp_add_abi_fixture(incomplete 2)
dcp_add_abi_fixture(current 3)
dcp_add_gtest(dcp_plugin_abi_test MODULE plugin_framework LAYER unit
    SOURCES unit/PluginAbiTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_runtime dcp_plugin_abi dcp_plugin_application nlohmann_json::nlohmann_json)
add_dependencies(dcp_plugin_abi_test dcp_abi_fixture_no_entry dcp_abi_fixture_baseline
    dcp_abi_fixture_incomplete dcp_abi_fixture_current)
target_compile_definitions(dcp_plugin_abi_test PRIVATE
    DCP_ABI_NO_ENTRY="$<TARGET_FILE:dcp_abi_fixture_no_entry>"
    DCP_ABI_BASELINE="$<TARGET_FILE:dcp_abi_fixture_baseline>"
    DCP_ABI_INCOMPLETE="$<TARGET_FILE:dcp_abi_fixture_incomplete>"
    DCP_ABI_FIXTURE="$<TARGET_FILE:dcp_abi_fixture_current>")

foreach(target IN ITEMS dcp_plugin_child_calls_test dcp_plugin_execution_runtime_test dcp_plugin_runtime_test dcp_plugin_runtime_rpc_test dcp_plugin_task_delivery_test)
    target_link_libraries(${target} PRIVATE dcp_plugin_abi nlohmann_json::nlohmann_json)
endforeach()
