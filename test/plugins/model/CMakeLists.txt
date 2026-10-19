# Plugins 模块测试

# 测试用极小算法 .so（string_ref + cstr 两种调用约定）
add_library(dcp_test_algo SHARED ${PROJECT_SOURCE_DIR}/test/plugins/model/unit/TestAlgo.cpp)
target_link_libraries(dcp_test_algo PRIVATE dcp::warnings)
set_target_properties(dcp_test_algo PROPERTIES OUTPUT_NAME test_algo)
target_compile_features(dcp_test_algo PRIVATE cxx_std_17)



# ===== 单元测试 =====

dcp_add_gtest(dcp_model_package_test
    MODULE model LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/model/unit/ModelPackageTest.cpp
    LIBS dcp_model_adapter nlohmann_json::nlohmann_json
)
add_dependencies(dcp_model_package_test dcp_test_algo)
target_compile_definitions(dcp_model_package_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)

dcp_add_gtest(dcp_model_executor_test
    MODULE model LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/model/unit/ModelExecutorTest.cpp
    LIBS dcp_model_adapter dcp_plugin_runtime
)
add_dependencies(dcp_model_executor_test dcp_test_algo)
target_compile_definitions(dcp_model_executor_test PRIVATE
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
)





dcp_add_gtest(dcp_model_process_test
    MODULE model LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/model/integration/ModelProcessTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src
             ${PROJECT_SOURCE_DIR}/test/support ${PROJECT_SOURCE_DIR}/src/platform/worker
    LIBS dcp_platform_application dcp_platform_node_transport dcp_platform_job_transport dcp_platform_execution_transport dcp_platform_api dcp_platform_job dcp_platform_node dcp_platform_execution dcp_platform_projection dcp_model_adapter dcp_plugin_rpc dcp_plugin_registration_rpc dcp_execution_codec dcp_protocol_task_lifecycle dcp::brpc
         SQLite::SQLite3 dcp::identity dcp_test_http_client nlohmann_json::nlohmann_json pthread)
add_dependencies(dcp_model_process_test dcp_model dcp_test_algo)
target_compile_definitions(dcp_model_process_test PRIVATE
    DCP_MODEL_PATH="$<TARGET_FILE:dcp_model>"
    DCP_TEST_ALGO_SO_PATH="$<TARGET_FILE:dcp_test_algo>"
    DCP_PLUGIN_SCHEMA_PATH="${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql")
set_tests_properties(dcp_model_process_test PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)


if(DCP_PYTHON3_EXECUTABLE)
    add_test(NAME dcp_model_cli_test COMMAND ${DCP_PYTHON3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/test/scripts/test_model_cli.py
        --model $<TARGET_FILE:dcp_model> --test-algorithm $<TARGET_FILE:dcp_test_algo>)
    dcp_label_test(dcp_model_cli_test model integration)
    set_tests_properties(dcp_model_cli_test PROPERTIES DCP_BUILD_TARGETS "dcp_model;dcp_test_algo" TIMEOUT 60)
endif()
