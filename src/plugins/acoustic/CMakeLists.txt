add_library(dcp_acoustic_execution STATIC AcousticExecutor.cpp AcousticWorkflow.cpp AcousticConfiguration.cpp)
target_include_directories(dcp_acoustic_execution PUBLIC ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_acoustic_execution PUBLIC dcp_plugin_api dcp_acoustic_preparation
    PRIVATE dcp_acoustic_solver dcp_acoustic_codec dcp_acoustic_request_codec dcp_acoustic_result_codec
    dcp::config dcp::warnings)
target_compile_definitions(dcp_acoustic_execution PRIVATE DCP_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")

add_executable(dcp_acoustic AcousticMain.cpp)
target_link_libraries(dcp_acoustic PRIVATE dcp_acoustic_execution dcp_plugin_application dcp_plugin_identity_resolver
    dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json OpenSSL::Crypto dcp::warnings)
set_target_properties(dcp_acoustic PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")