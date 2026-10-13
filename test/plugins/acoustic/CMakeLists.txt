dcp_add_gtest(dcp_acoustic_workflow_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticWorkflowTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src
    LIBS dcp_acoustic_execution dcp_environment dcp_acoustic_core dcp_protocol_acoustic_v2 dcp_acoustic_codec nlohmann_json::nlohmann_json
    netCDF::netcdf dcp::identity)
# 正式 HTTP 消费者使用完整原格式家族；generic CF 夹具仍归环境模块。
add_executable(dcp_acoustic_native_fixture_tool EXCLUDE_FROM_ALL
    integration/NativeEnvironmentFixtureMain.cpp)
target_include_directories(dcp_acoustic_native_fixture_tool PRIVATE
    ${PROJECT_SOURCE_DIR}/test ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src)
target_link_libraries(dcp_acoustic_native_fixture_tool PRIVATE
    dcp_acoustic_types dcp_environment dcp::identity netCDF::netcdf dcp::warnings)
foreach(topology same_instance separate_operations remote)
    dcp_add_script_test(NAME dcp_acoustic_calculation_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/system/test_calculation_http.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_acoustic>
            --fixture $<TARGET_FILE:dcp_acoustic_native_fixture_tool> --consumer $<TARGET_FILE:dcp_acoustic_result_consumer>
            --topology ${topology}
        BUILD_TARGETS dcp_platform dcp_acoustic dcp_acoustic_native_fixture_tool dcp_acoustic_result_consumer
        MODULE acoustic LAYER system TIMEOUT 120)
endforeach()
target_link_options(dcp_acoustic_workflow_test PRIVATE -Wl,--wrap=nc_get_vara_double)

# 独立核对实际协议往返后的物理输入和原场结果，不安装或借用数值私有头。
add_executable(dcp_acoustic_physical_input_consumer EXCLUDE_FROM_ALL
    physical/AcousticPhysicalInputMain.cpp)
target_include_directories(dcp_acoustic_physical_input_consumer PRIVATE
    ${PROJECT_SOURCE_DIR}/test ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src)
target_link_libraries(dcp_acoustic_physical_input_consumer PRIVATE
    dcp_acoustic_execution dcp_environment dcp_acoustic_core dcp_acoustic_codec
    dcp::config nlohmann_json::nlohmann_json dcp::warnings)

dcp_add_gtest(dcp_acoustic_input_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticInputTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src
    LIBS dcp_acoustic_execution dcp_acoustic_types dcp_acoustic_codec dcp_environment
    nlohmann_json::nlohmann_json)
dcp_add_gtest(dcp_acoustic_section_executor_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticSectionExecutorTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src
    LIBS dcp_acoustic_execution dcp_acoustic_core dcp_acoustic_codec dcp_protocol_acoustic_v2 dcp_environment nlohmann_json::nlohmann_json)
target_link_options(dcp_acoustic_section_executor_test PRIVATE
    -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
    -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)
target_compile_definitions(dcp_acoustic_section_executor_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures")
# 完整计划、原请求解释及结果收集由插件拥有。
dcp_add_gtest(dcp_acoustic_calculation_json_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/CalculationJsonTest.cpp

    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_acoustic_codec dcp_environment nlohmann_json::nlohmann_json)

dcp_add_gtest(dcp_acoustic_calculation_plan_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticCalculationPlanTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_acoustic_types)

dcp_add_gtest(dcp_acoustic_data_catalog_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticDataCatalogTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_acoustic_types dcp_environment netCDF::netcdf dcp::identity dcp::config)

dcp_add_gtest(dcp_acoustic_preparation_integration_test
    MODULE acoustic LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/integration/AcousticPreparationIntegrationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_environment dcp_acoustic_core dcp_acoustic_codec dcp_identity netCDF::netcdf)

dcp_add_gtest(dcp_acoustic_preparation_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticPreparationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_environment dcp_acoustic_core dcp_acoustic_codec dcp_identity nlohmann_json::nlohmann_json netCDF::netcdf
)

dcp_add_gtest(dcp_acoustic_result_assembler_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticResultAssemblerTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_acoustic_core dcp_acoustic_codec dcp_environment)

target_compile_definitions(dcp_acoustic_preparation_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures"
    DCP_ENVIRONMENT_DATA_DIRECTORY="${PROJECT_SOURCE_DIR}/data")
