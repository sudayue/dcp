add_executable(dcp_plugin_probe PluginProbeMain.cpp)
target_link_libraries(dcp_plugin_probe PRIVATE dcp_execution_codec dcp_protocol_plugin_v4 dcp::brpc dcp::net dcp::identity nlohmann_json::nlohmann_json dcp::warnings)
set_target_properties(dcp_plugin_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
