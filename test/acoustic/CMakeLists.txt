dcp_add_gtest(dcp_acoustic_contract_test
    SOURCES unit/InputContractTest.cpp AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_contract
)
dcp_add_gtest(dcp_acoustic_solver_test
    SOURCES unit/TlSolverTest.cpp AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_solver nlohmann_json::nlohmann_json
)
target_compile_definitions(dcp_acoustic_solver_test PRIVATE
    DCP_ACOUSTIC_TEST_THREAD_LAUNCH=1
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
# 拦截共享 libstdc++ 发起的 pthread_create；只作用于求解测试可执行文件。
target_link_libraries(dcp_acoustic_solver_test PRIVATE ${CMAKE_DL_LIBS})
dcp_add_gtest(dcp_acoustic_section_codec_test
    SOURCES unit/SectionCodecTest.cpp AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_codec dcp_protocol_acoustic_v1
)
dcp_add_gtest(dcp_acoustic_preparation_test
    SOURCES unit/AcousticPreparationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_preparation dcp_identity nlohmann_json::nlohmann_json netCDF::netcdf
)
target_compile_definitions(dcp_acoustic_preparation_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    DCP_ENVIRONMENT_DATA_DIRECTORY="${PROJECT_SOURCE_DIR}/data")

if(DCP_PYTHON3_EXECUTABLE)
    dcp_add_script_test(NAME dcp_acoustic_pchip_diagnostic_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/RunPchipDiagnostics.py
            --output ${PROJECT_BINARY_DIR}/verification/pchip-diagnostics
        MODULE acoustic LAYER unit TIMEOUT 120 RUN_SERIAL)
endif()
target_compile_definitions(dcp_acoustic_section_codec_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# 分配记录器同时覆盖标准容器和静态数值实现中的 Eigen C 分配。
foreach(target dcp_acoustic_contract_test dcp_acoustic_solver_test dcp_acoustic_section_codec_test)
    target_link_options(${target} PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
        -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)
endforeach()

dcp_add_gtest(dcp_acoustic_calculation_plan_test
    SOURCES unit/AcousticCalculationPlanTest.cpp LIBS dcp_acoustic_contract)
dcp_add_gtest(dcp_acoustic_field_composition_test
    SOURCES unit/AcousticFieldCompositionTest.cpp LIBS dcp_acoustic_contract)
dcp_add_gtest(dcp_acoustic_preparation_integration_test
    SOURCES integration/AcousticPreparationIntegrationTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_preparation dcp_acoustic_solver dcp_acoustic_codec dcp_identity netCDF::netcdf)
dcp_add_gtest(dcp_acoustic_calculation_json_test
    SOURCES unit/CalculationJsonTest.cpp
    LIBS dcp_acoustic_request_codec nlohmann_json::nlohmann_json)

dcp_add_gtest(dcp_acoustic_data_catalog_test
    SOURCES unit/AcousticDataCatalogTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_preparation netCDF::netcdf dcp::identity)

dcp_add_gtest(dcp_acoustic_calculation_codec_test
    SOURCES unit/CalculationCodecTest.cpp AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_result_codec dcp_protocol_acoustic_v1)
target_link_options(dcp_acoustic_calculation_codec_test PRIVATE
    -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
    -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)

add_executable(dcp_acoustic_result_consumer EXCLUDE_FROM_ALL integration/CalculationConsumerMain.cpp)
target_link_libraries(dcp_acoustic_result_consumer PRIVATE dcp_protocol_acoustic_v1
    nlohmann_json::nlohmann_json dcp::warnings)

dcp_add_gtest(dcp_acoustic_workflow_test
    SOURCES unit/AcousticWorkflowTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution dcp_protocol_acoustic_v1 dcp_acoustic_codec nlohmann_json::nlohmann_json
    netCDF::netcdf dcp::identity)

foreach(topology same_instance separate_operations remote)
    dcp_add_script_test(NAME dcp_acoustic_calculation_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_calculation_http.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_acoustic>
            --fixture $<TARGET_FILE:dcp_environment_fixture_tool> --consumer $<TARGET_FILE:dcp_acoustic_result_consumer>
            --topology ${topology}
        BUILD_TARGETS dcp_platform dcp_acoustic dcp_environment_fixture_tool dcp_acoustic_result_consumer
        MODULE acoustic LAYER system TIMEOUT 120)
endforeach()

# 旧消费者的业务回归迁入正式合同与双操作插件，保留原断言。
dcp_add_gtest(dcp_acoustic_result_assembler_test
    SOURCES unit/AcousticResultAssemblerTest.cpp LIBS dcp_acoustic_contract)
dcp_add_gtest(dcp_acoustic_section_executor_test
    SOURCES unit/AcousticSectionExecutorTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_execution nlohmann_json::nlohmann_json)
target_compile_definitions(dcp_acoustic_section_executor_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
