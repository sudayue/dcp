# Plugins 模块测试
#
# dcp_model_loader_test：直接编译 ModelLoader.cpp 进测试二进制（不走 dlopen loader.so），
# 以极小 libtest_algo.so 为 fixture，覆盖算法名原样 / modelName 规范化 / Execute 双约定 /
# 负例不崩溃 / function[] 回退。

# 测试用极小算法 .so（string_ref + cstr 两种调用约定）
add_library(dcp_test_algo SHARED unit/TestAlgo.cpp)
target_include_directories(dcp_test_algo PRIVATE ${PROJECT_SOURCE_DIR}/src)
set_target_properties(dcp_test_algo PROPERTIES OUTPUT_NAME test_algo)
target_compile_features(dcp_test_algo PRIVATE cxx_std_17)

dcp_add_gtest(dcp_model_loader_test
    SOURCES unit/ModelLoaderTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Runtime/ModelLoader.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Runtime/ModelExecutionRuntime.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Package/ModelPackageParser.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Package/SharedLibraryHandle.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/common
             ${PROJECT_SOURCE_DIR}/src
    LIBS spdlog::spdlog nlohmann_json::nlohmann_json OpenSSL::Crypto dl pthread
)
add_dependencies(dcp_model_loader_test dcp_test_algo)
target_compile_definitions(dcp_model_loader_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)

if(DCP_PYTHON3_EXECUTABLE)
    add_test(
        NAME dcp_model_host_cli_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_model_host_cli.py
                --model-host $<TARGET_FILE:dcp_model_host>
                --test-algorithm $<TARGET_FILE:dcp_test_algo>
    )
    set_tests_properties(dcp_model_host_cli_test PROPERTIES TIMEOUT 60)

    add_test(
        NAME dcp_plugin_host_cli_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_plugin_host_cli.py
                --plugin-host $<TARGET_FILE:dcp_plugin_host>
    )
    set_tests_properties(dcp_plugin_host_cli_test PROPERTIES TIMEOUT 60)
endif()

dcp_add_gtest(dcp_model_registry_test
    SOURCES unit/ModelRegistryTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Registry/ModelRegistry.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/plugins/Model/Registry
    LIBS SQLite::SQLite3
)

dcp_add_gtest(dcp_model_registration_helper_test
    SOURCES unit/RegistrationHelperTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Model/Registration/RegistrationHelper.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/plugins/Model
    LIBS dcp::log dcp_plugin_registration
)

dcp_add_gtest(dcp_model_host_worker_registration_test
    SOURCES integration/ModelHostWorkerRegistrationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/worker
             ${PROJECT_SOURCE_DIR}/test/common/integration
    LIBS dcp::brpc dcp_worker_core SQLite::SQLite3 dcp::identity
)
add_dependencies(dcp_model_host_worker_registration_test dcp_model_host dcp_test_algo)
target_compile_definitions(dcp_model_host_worker_registration_test PRIVATE
    DCP_MODEL_HOST_PATH="$<TARGET_FILE:dcp_model_host>"
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)
set_tests_properties(dcp_model_host_worker_registration_test PROPERTIES TIMEOUT 30)

dcp_add_gtest(dcp_plugin_registration_session_test
    SOURCES integration/RegistrationSessionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/Core/Registration
    LIBS dcp::brpc dcp_plugin_registration
)

dcp_add_gtest(dcp_plugin_host_service_test
    SOURCES unit/PluginHostServiceTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Host/PluginHostService.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/plugins/Host
    LIBS dcp::log dcp::brpc dcp::plugin_sdk dcp::protocol dcp_plugin_execution dcp_plugin_result_json dcp::identity
)

dcp_add_gtest(dcp_plugin_host_config_test
    SOURCES unit/PluginHostConfigTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/Host/PluginHostConfig.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/src/plugins
    LIBS dcp::config dcp::log
)

dcp_add_gtest(dcp_plugin_host_registry_test
    SOURCES unit/HostRegistryTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_host_registry SQLite::SQLite3
)

dcp_add_gtest(dcp_plugin_execution_store_test
    SOURCES unit/ExecutionStoreTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS dcp_plugin_execution
)

dcp_add_gtest(dcp_plugins_core_types_test
    SOURCES unit/PluginTypesTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src
    LIBS
)

message(STATUS "Plugin module tests configured:")
message(STATUS "  - dcp_model_loader_test (unit)")
message(STATUS "  - dcp_model_registry_test (unit)")
message(STATUS "  - dcp_model_registration_helper_test (unit)")
message(STATUS "  - dcp_model_host_cli_test (integration)")
message(STATUS "  - dcp_plugin_host_cli_test (integration)")
message(STATUS "  - dcp_model_host_worker_registration_test (integration)")
message(STATUS "  - dcp_plugin_registration_session_test (integration)")
message(STATUS "  - dcp_plugin_host_service_test (unit)")
message(STATUS "  - dcp_plugin_host_config_test (unit)")
message(STATUS "  - dcp_plugin_host_registry_test (unit)")
message(STATUS "  - dcp_plugin_execution_store_test (unit)")
message(STATUS "  - dcp_plugins_core_types_test (unit)")
