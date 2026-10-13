add_library(dcp_acoustic_execution STATIC
    src/application/AcousticPlugin.cpp
    src/application/AcousticConfiguration.cpp
    src/request/CalculationJson.cpp
    src/request/AcousticInput.cpp
    src/calculation/AcousticCase.cpp
    src/calculation/CalculationPlan.cpp
    src/calculation/ResultAssembler.cpp
    src/calculation/AcousticDataCatalog.cpp
    src/calculation/AcousticEnvironmentPreparer.cpp
    src/calculation/AcousticWorkflow.cpp
    src/calculation/CalculationSession.cpp
    src/execution/AcousticExecutor.cpp
)
target_include_directories(dcp_acoustic_execution
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(dcp_acoustic_execution
    PUBLIC dcp_plugin_api
    PRIVATE dcp_environment dcp_acoustic_core dcp_acoustic_codec
        nlohmann_json::nlohmann_json dcp::config dcp::warnings
)
target_compile_definitions(dcp_acoustic_execution PRIVATE DCP_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")

add_executable(dcp_acoustic src/AcousticMain.cpp)
target_link_libraries(dcp_acoustic PRIVATE dcp_acoustic_execution dcp_plugin_application dcp_plugin_identity_resolver
    dcp_acoustic_codec dcp::brpc dcp::log dcp::config gflags::gflags
    nlohmann_json::nlohmann_json dcp::crypto dcp::warnings)
set_target_properties(dcp_acoustic PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
