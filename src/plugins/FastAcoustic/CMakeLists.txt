include("${PROJECT_SOURCE_DIR}/cmake/DcpFastAfModel.cmake")

set(DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application/FastAcousticPlugin.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application/FastAcousticConfiguration.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/execution/FastAcousticExecutor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/execution/FastAcousticResult.cpp
    CACHE INTERNAL "已准备断面插件实现源，测试直接消费正式实现"
)
add_executable(dcp_fast_acoustic_plugin src/FastAcousticMain.cpp ${DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES})
target_include_directories(dcp_fast_acoustic_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(dcp_fast_acoustic_plugin PRIVATE
    dcp_fast_acoustic_core dcp_plugin_application dcp_plugin_identity_resolver
    dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json dcp::crypto dcp::warnings
)
target_compile_definitions(dcp_fast_acoustic_plugin PRIVATE DCP_FAST_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")
set_target_properties(dcp_fast_acoustic_plugin PROPERTIES
    OUTPUT_NAME dcp_plugin_acoustic RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
