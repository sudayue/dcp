add_executable(dcp_acoustic_native_environment_consumer
    NativeEnvironmentConsumer.cpp
)
target_link_libraries(dcp_acoustic_native_environment_consumer PRIVATE
    dcp_environment netCDF::netcdf nlohmann_json::nlohmann_json dcp::warnings
)

if(DCP_PYTHON3_EXECUTABLE)
    dcp_add_script_test(NAME dcp_acoustic_native_environment_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/RunNativeComparison.py
            --executable $<TARGET_FILE:dcp_acoustic_native_environment_consumer>
            --output ${PROJECT_BINARY_DIR}/verification/native-environment
        MODULE acoustic LAYER integration TIMEOUT 180
        BUILD_TARGETS dcp_acoustic_native_environment_consumer
    )
endif()

# 只用于原物理输入逐值与科学结果对照，不进入安装或生产入口。
add_executable(dcp_acoustic_direct_physics_consumer EXCLUDE_FROM_ALL
    DirectPhysicsConsumerMain.cpp
)
target_link_libraries(dcp_acoustic_direct_physics_consumer PRIVATE
    dcp_acoustic_core dcp_acoustic_codec nlohmann_json::nlohmann_json dcp::warnings
)

if(DCP_PYTHON3_EXECUTABLE)
    dcp_add_script_test(NAME dcp_acoustic_scenario_tools_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/test/modules/acoustic/reference/scenarios/TestScenarioTools.py
        MODULE acoustic LAYER unit TIMEOUT 30
    )
endif()
