# Plugins 模块测试

# 测试用极小算法 .so（string_ref + cstr 两种调用约定）
add_library(dcp_test_algo SHARED unit/TestAlgo.cpp)
set_target_properties(dcp_test_algo PROPERTIES OUTPUT_NAME test_algo)
target_compile_features(dcp_test_algo PRIVATE cxx_std_17)

add_library(dcp_test_blocking_plugin SHARED unit/BlockingPlugin.cpp)
target_include_directories(dcp_test_blocking_plugin PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_features(dcp_test_blocking_plugin PRIVATE cxx_std_17)
target_link_libraries(dcp_test_blocking_plugin PRIVATE nlohmann_json::nlohmann_json pthread dcp::warnings)

# ===== 单元测试 =====

dcp_add_gtest(dcp_plugin_identity_resolver_test
    SOURCES unit/PluginIdentityResolverTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_identity_resolver SQLite::SQLite3
)

dcp_add_gtest(dcp_model_executor_test
    SOURCES unit/ModelExecutorTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Executor/ModelExecutor.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Core/PackagePath.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/common
    LIBS dcp::log dcp::plugin_identity dcp_plugin_identity_resolver
         nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 dl pthread
)
add_dependencies(dcp_model_executor_test dcp_test_algo)
target_compile_definitions(dcp_model_executor_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)

dcp_add_gtest(dcp_host_executor_test
    SOURCES unit/HostExecutorTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Host/Executor/HostExecutor.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Core/PackagePath.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/common
    LIBS dcp::log dcp::plugin_identity dcp_plugin_identity_resolver dcp::yaml_cpp OpenSSL::Crypto SQLite::SQLite3 dl pthread
)
add_dependencies(dcp_host_executor_test dcp_demo_model_plugin)
target_compile_definitions(dcp_host_executor_test PRIVATE
    DCP_TEST_HOST_PLUGIN_DIR="${PROJECT_BINARY_DIR}/plugins/demo_model"
)

dcp_add_gtest(dcp_plugin_runtime_test
    SOURCES unit/PluginRuntimeTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_runtime pthread
)

dcp_add_gtest(dcp_plugin_runtime_v2_adapter_test
    SOURCES unit/PluginRuntimeV2AdapterTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_rpc dcp::brpc pthread
)

dcp_add_gtest(dcp_plugin_process_config_test
    SOURCES unit/PluginProcessConfigTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/plugins
    LIBS dcp_plugin_app
)

dcp_add_gtest(dcp_plugins_core_types_test
    SOURCES unit/PluginTypesTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp::plugin_identity
)

dcp_add_gtest(dcp_model_host_app_test
    SOURCES unit/ModelHostAppTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/App/ModelHostApp.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Executor/ModelExecutor.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Core/PackagePath.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/common
    LIBS dcp::brpc dcp::log dcp::identity dcp_plugin_runtime dcp_plugin_rpc dcp_plugin_app
         nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 dl pthread
)
add_dependencies(dcp_model_host_app_test dcp_test_algo)
target_compile_definitions(dcp_model_host_app_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)

dcp_add_gtest(dcp_plugin_host_app_test
    SOURCES unit/PluginHostAppTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Host/App/PluginHostApp.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Host/Executor/HostExecutor.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Core/PackagePath.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/common
    LIBS dcp::brpc dcp::log dcp::identity dcp::yaml_cpp
         dcp_plugin_runtime dcp_plugin_rpc dcp_plugin_app OpenSSL::Crypto SQLite::SQLite3 dl pthread
)
add_dependencies(dcp_plugin_host_app_test dcp_demo_model_plugin)
target_compile_definitions(dcp_plugin_host_app_test PRIVATE
    DCP_TEST_HOST_PLUGIN_DIR="${PROJECT_BINARY_DIR}/plugins/demo_model"
)

# ===== 集成测试 =====

if(DCP_PYTHON3_EXECUTABLE)
    add_test(
        NAME dcp_model_host_cli_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_model_host_cli.py
                --model-host $<TARGET_FILE:dcp_model_host>
                --test-algorithm $<TARGET_FILE:dcp_test_algo>
    )
    dcp_label_test(dcp_model_host_cli_test plugin integration)
    set_tests_properties(dcp_model_host_cli_test PROPERTIES DCP_BUILD_TARGETS "dcp_model_host;dcp_test_algo")
    set_tests_properties(dcp_model_host_cli_test PROPERTIES TIMEOUT 60)

    add_test(
        NAME dcp_plugin_host_cli_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_plugin_host_cli.py
                --plugin-host $<TARGET_FILE:dcp_plugin_host>
    )
    dcp_label_test(dcp_plugin_host_cli_test plugin integration)
    set_tests_properties(dcp_plugin_host_cli_test PROPERTIES DCP_BUILD_TARGETS dcp_plugin_host)
    set_tests_properties(dcp_plugin_host_cli_test PROPERTIES TIMEOUT 60)
endif()

dcp_add_gtest(dcp_model_host_worker_registration_test
    SOURCES integration/ModelHostWorkerRegistrationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/worker
             ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp_worker_rpc dcp_worker_runtime dcp::brpc SQLite::SQLite3 dcp::identity
)
add_dependencies(dcp_model_host_worker_registration_test dcp_model_host dcp_plugin_host dcp_test_algo dcp_test_blocking_plugin)
target_compile_definitions(dcp_model_host_worker_registration_test PRIVATE
    DCP_PLUGIN_HOST_PATH="$<TARGET_FILE:dcp_plugin_host>"
    DCP_TEST_BLOCKING_SO="$<TARGET_FILE:dcp_test_blocking_plugin>"
    DCP_MODEL_HOST_PATH="$<TARGET_FILE:dcp_model_host>"
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)
set_tests_properties(dcp_model_host_worker_registration_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_registration_session_test
    SOURCES integration/RegistrationSessionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_rpc dcp_protocol_worker_v2 dcp::brpc
)

dcp_add_gtest(dcp_plugin_registration_client_v2_test
    SOURCES integration/PluginRegistrationClientV2Test.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_rpc dcp_protocol_worker_v2 dcp::brpc
)

message(STATUS "Plugin module tests configured:")
message(STATUS "  - dcp_plugin_identity_resolver_test (unit)")
message(STATUS "  - dcp_model_executor_test (unit)")
message(STATUS "  - dcp_host_executor_test (unit)")
message(STATUS "  - dcp_plugin_runtime_test (unit)")
message(STATUS "  - dcp_plugin_runtime_v2_adapter_test (unit)")
message(STATUS "  - dcp_plugin_process_config_test (unit)")
message(STATUS "  - dcp_plugins_core_types_test (unit)")
message(STATUS "  - dcp_model_host_app_test (unit)")
message(STATUS "  - dcp_plugin_host_app_test (unit)")
message(STATUS "  - dcp_model_host_cli_test (integration)")
message(STATUS "  - dcp_plugin_host_cli_test (integration)")
message(STATUS "  - dcp_model_host_worker_registration_test (integration)")
message(STATUS "  - dcp_plugin_registration_session_test (integration)")
message(STATUS "  - dcp_plugin_registration_client_v2_test (integration)")

dcp_add_gtest(dcp_plugin_core_test
    SOURCES unit/PluginExecutionStateTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_core
)
