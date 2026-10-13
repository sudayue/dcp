add_subdirectory(reference/v1)

dcp_add_gtest(dcp_acoustic_public_header_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/AcousticPublicHeaderTest.cpp
    LIBS dcp_acoustic_core
)

dcp_add_gtest(dcp_acoustic_native_preparation_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/native/TypedEnvironmentPreparationTest.cpp
    LIBS dcp_acoustic_core dcp_environment
)

dcp_add_gtest(dcp_acoustic_sampled_physics_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/native/SampledPhysicsTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_core dcp_acoustic_codec dcp_environment dcp_protocol_acoustic_v2
)

dcp_add_gtest(dcp_acoustic_contract_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/InputContractTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_types
)
dcp_add_gtest(dcp_acoustic_solver_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/TlSolverTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_core nlohmann_json::nlohmann_json
)
target_compile_definitions(dcp_acoustic_solver_test PRIVATE
    DCP_ACOUSTIC_TEST_THREAD_LAUNCH=1
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures")
# 拦截共享 libstdc++ 发起的 pthread_create；只作用于求解测试可执行文件。
target_link_libraries(dcp_acoustic_solver_test PRIVATE ${CMAKE_DL_LIBS})
dcp_add_gtest(dcp_acoustic_section_codec_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/SectionCodecTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_codec dcp_protocol_acoustic_v2
)

if(DCP_PYTHON3_EXECUTABLE)
    dcp_add_script_test(NAME dcp_acoustic_pchip_diagnostic_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/modules/acoustic/diagnostics/RunPchipDiagnostics.py
            --output ${PROJECT_BINARY_DIR}/verification/pchip-diagnostics
        MODULE acoustic LAYER unit TIMEOUT 120 RUN_SERIAL)
endif()
target_compile_definitions(dcp_acoustic_section_codec_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures")

# 分配记录器同时覆盖标准容器和静态数值实现中的 Eigen C 分配。
foreach(target dcp_acoustic_contract_test dcp_acoustic_solver_test dcp_acoustic_section_codec_test)
    target_link_options(${target} PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
        -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)
endforeach()

dcp_add_gtest(dcp_acoustic_field_composition_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/AcousticFieldCompositionTest.cpp LIBS dcp_acoustic_core)

dcp_add_gtest(dcp_acoustic_original_field_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/AcousticOriginalFieldTest.cpp
    LIBS dcp_acoustic_core)

dcp_add_gtest(dcp_acoustic_calculation_codec_test
    MODULE acoustic LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/acoustic/unit/CalculationCodecTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_codec dcp_protocol_acoustic_v2)
target_link_options(dcp_acoustic_calculation_codec_test PRIVATE
    -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
    -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)

add_executable(dcp_acoustic_result_consumer EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/test/modules/acoustic/integration/CalculationConsumerMain.cpp)
target_link_libraries(dcp_acoustic_result_consumer PRIVATE dcp_protocol_acoustic_v2
    nlohmann_json::nlohmann_json dcp::warnings)

# 旧消费者的业务回归迁入正式合同与双操作插件，保留原断言。

add_subdirectory(native)
