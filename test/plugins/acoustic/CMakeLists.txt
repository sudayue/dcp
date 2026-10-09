dcp_add_gtest(dcp_acoustic_workflow_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticWorkflowTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_protocol_acoustic_v1 dcp_acoustic_codec nlohmann_json::nlohmann_json
    netCDF::netcdf dcp::identity)
foreach(topology same_instance separate_operations remote)
    dcp_add_script_test(NAME dcp_acoustic_calculation_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/system/test_calculation_http.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_acoustic>
            --fixture $<TARGET_FILE:dcp_environment_fixture_tool> --consumer $<TARGET_FILE:dcp_acoustic_result_consumer>
            --topology ${topology}
        BUILD_TARGETS dcp_platform dcp_acoustic dcp_environment_fixture_tool dcp_acoustic_result_consumer
        MODULE acoustic LAYER system TIMEOUT 120)
endforeach()
dcp_add_gtest(dcp_acoustic_section_executor_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/plugins/acoustic/unit/AcousticSectionExecutorTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution nlohmann_json::nlohmann_json)
target_compile_definitions(dcp_acoustic_section_executor_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures")