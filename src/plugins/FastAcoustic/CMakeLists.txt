include("${PROJECT_SOURCE_DIR}/cmake/DcpFastAfModel.cmake")

add_library(dcp_fast_acoustic_result_codec STATIC AcousticResultCodec.cpp)
target_include_directories(dcp_fast_acoustic_result_codec PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_fast_acoustic_result_codec PRIVATE dcp::warnings)

add_library(dcp_fast_acoustic_executor STATIC AcousticExecutor.cpp)
target_include_directories(dcp_fast_acoustic_executor PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_fast_acoustic_executor
    PUBLIC dcp_plugin_api nlohmann_json::nlohmann_json
    PRIVATE dcp_fast_acoustic_core dcp_fast_acoustic_result_codec dcp::warnings)

set(DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/FastAcousticPlugin.cpp
    CACHE INTERNAL "已准备断面插件实现源，测试直接消费正式实现"
)
add_executable(dcp_fast_acoustic_plugin FastAcousticMain.cpp ${DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES})
target_include_directories(dcp_fast_acoustic_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(dcp_fast_acoustic_plugin PRIVATE
    dcp_fast_acoustic_executor dcp_plugin_json_input dcp_plugin_input_snapshot dcp_plugin_application dcp_plugin_identity_resolver
    dcp::managed_process dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json dcp::warnings
)
target_compile_definitions(dcp_fast_acoustic_plugin PRIVATE DCP_FAST_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")
set_target_properties(dcp_fast_acoustic_plugin PROPERTIES
    OUTPUT_NAME dcp_plugin_acoustic RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
