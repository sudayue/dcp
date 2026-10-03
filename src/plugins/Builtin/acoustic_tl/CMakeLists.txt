add_library(dcp_acoustic_tl_executor STATIC AcousticTlExecutor.cpp)
target_include_directories(dcp_acoustic_tl_executor PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_acoustic_tl_executor PUBLIC dcp::execution_contract dcp_acoustic_contract
    PRIVATE dcp_acoustic_solver dcp::warnings)
target_compile_definitions(dcp_acoustic_tl_executor PRIVATE DCP_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")
add_executable(dcp_acoustic_tl AcousticTlMain.cpp)
target_link_libraries(dcp_acoustic_tl PRIVATE dcp_acoustic_tl_executor dcp_plugin_app dcp_plugin_identity_resolver
    dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json OpenSSL::Crypto dcp::warnings)
set_target_properties(dcp_acoustic_tl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
