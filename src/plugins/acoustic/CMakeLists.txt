set(DCP_ACOUSTIC_IMPLEMENTATION_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application/AcousticPlugin.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application/AcousticConfiguration.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/execution/PreparedFieldExecutor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/execution/BellhopSolver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/execution/InputSnapshotWriter.cpp
    CACHE INTERNAL "已准备断面插件实现源，测试直接消费正式实现"
)
add_executable(dcp_acoustic src/AcousticMain.cpp ${DCP_ACOUSTIC_IMPLEMENTATION_SOURCES})
target_include_directories(dcp_acoustic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(dcp_acoustic PRIVATE
    dcp_prepared_field dcp_fastaf_bellhop_core dcp_plugin_application dcp_plugin_identity_resolver
    dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json dcp::crypto dcp::warnings
)
target_compile_definitions(dcp_acoustic PRIVATE DCP_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}")
set_target_properties(dcp_acoustic PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")