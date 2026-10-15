# 外部 Model 包适配实现；运行框架独立位于 plugins/framework。
add_library(dcp_model_adapter STATIC
    ModelPackage.cpp
    ModelLibrary.cpp
    ModelExecutor.cpp
)
target_include_directories(dcp_model_adapter PUBLIC ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_model_adapter PUBLIC dcp_plugin_api
    PRIVATE dcp::warnings nlohmann_json::nlohmann_json dcp::crypto ${CMAKE_DL_LIBS})

add_executable(dcp_model ModelMain.cpp)
target_include_directories(dcp_model PRIVATE ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_model PRIVATE dcp_model_adapter dcp_plugin_application dcp_plugin_identity_resolver
    dcp::brpc dcp::log dcp::config gflags::gflags nlohmann_json::nlohmann_json dcp::warnings)
set_target_properties(dcp_model PROPERTIES
    OUTPUT_NAME dcp_plugin_model RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
