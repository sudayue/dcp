# Plugins 模块测试

# 测试用极小算法 .so（string_ref + cstr 两种调用约定）
add_library(dcp_test_algo SHARED unit/TestAlgo.cpp)
set_target_properties(dcp_test_algo PROPERTIES OUTPUT_NAME test_algo)
target_compile_features(dcp_test_algo PRIVATE cxx_std_17)



# ===== 单元测试 =====

dcp_add_gtest(dcp_model_package_test
    SOURCES unit/ModelPackageTest.cpp
    LIBS dcp_model_adapter nlohmann_json::nlohmann_json
)
add_dependencies(dcp_model_package_test dcp_test_algo)
target_compile_definitions(dcp_model_package_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)

dcp_add_gtest(dcp_plugin_identity_resolver_test
    SOURCES unit/PluginIdentityResolverTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_identity_resolver SQLite::SQLite3 dcp::identity
)

target_compile_definitions(dcp_plugin_identity_resolver_test PRIVATE
    DCP_PLUGIN_SCHEMA_PATH="${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql"
)

dcp_add_gtest(dcp_model_executor_test
    SOURCES unit/ModelExecutorTest.cpp
    LIBS dcp_model_adapter
)
add_dependencies(dcp_model_executor_test dcp_test_algo)
target_compile_definitions(dcp_model_executor_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)





dcp_add_gtest(dcp_plugin_runtime_test
    SOURCES unit/PluginRuntimeTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_runtime pthread
)

set_tests_properties(dcp_plugin_runtime_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_workflow_runtime_test
    SOURCES unit/WorkflowRuntimeTest.cpp
    LIBS dcp_plugin_runtime pthread
)
set_tests_properties(dcp_plugin_workflow_runtime_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_runtime_rpc_test
    SOURCES unit/PluginRuntimeRpcTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_rpc dcp::execution_rpc_codec dcp::identity dcp::brpc pthread
)
set_tests_properties(dcp_plugin_runtime_rpc_test PROPERTIES TIMEOUT 30)



dcp_add_gtest(dcp_plugin_host_lifecycle_test
    SOURCES unit/PluginHostLifecycleTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_app dcp_plugin_rpc dcp::execution_rpc_codec dcp::brpc pthread
)
set_tests_properties(dcp_plugin_host_lifecycle_test PROPERTIES TIMEOUT 30)













# ===== 集成测试 =====








dcp_add_gtest(dcp_plugin_registration_session_test
    SOURCES integration/RegistrationSessionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_rpc dcp_protocol_worker_v3 dcp::brpc
)
set_tests_properties(dcp_plugin_registration_session_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_registration_client_test
    SOURCES integration/PluginRegistrationClientTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_rpc dcp_protocol_worker_v3 dcp::brpc pthread
)
set_tests_properties(dcp_plugin_registration_client_test PROPERTIES TIMEOUT 30)



















if(DCP_PYTHON3_EXECUTABLE)
    add_test(NAME dcp_model_cli_test COMMAND ${DCP_PYTHON3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/test/scripts/test_model_cli.py
        --model $<TARGET_FILE:dcp_model> --test-algorithm $<TARGET_FILE:dcp_test_algo>)
    dcp_label_test(dcp_model_cli_test plugin integration)
    set_tests_properties(dcp_model_cli_test PROPERTIES DCP_BUILD_TARGETS "dcp_model;dcp_test_algo" TIMEOUT 60)
endif()

dcp_add_gtest(dcp_model_process_test
    SOURCES integration/ModelProcessTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/test/common/integration ${PROJECT_SOURCE_DIR}/src/platform/worker
    LIBS dcp_master_app dcp_platform_rpc dcp_platform_runtime dcp_worker_app dcp_model_adapter dcp_platform_rpc dcp_platform_runtime dcp::execution_rpc_codec dcp_protocol_plugin_v3 dcp::brpc
         SQLite::SQLite3 dcp::identity dcp::httplib nlohmann_json::nlohmann_json pthread)
add_dependencies(dcp_model_process_test dcp_model dcp_test_algo)
target_compile_definitions(dcp_model_process_test PRIVATE
    DCP_MODEL_PATH="$<TARGET_FILE:dcp_model>"
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
    DCP_PLUGIN_SCHEMA_PATH="${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql")
set_tests_properties(dcp_model_process_test PROPERTIES TIMEOUT 45)

dcp_add_gtest(dcp_plugin_process_options_test
    SOURCES unit/PluginProcessOptionsTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform
    LIBS dcp_plugin_app dcp::config dcp::identity)
