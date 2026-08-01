# dcp_model_host - ZIP 算法包（函数指针 + JSON in/out）单模型宿主
#
# 直接编译 ModelExecutor 进本可执行文件，
# 由 ModelExecutor::Load 内部 dlopen(RTLD_NOW | RTLD_LOCAL) 加载第三方预编译算法 .so，
# 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
# plugin_id 由 PluginIdentityResolver 只读查询插件权威数据库（plugin.db，SQLite）得到。

add_executable(dcp_model_host
    ModelHostMain.cpp
    ModelHostService.cpp
    Registration/RegistrationHelper.cpp
    Executor/ModelExecutor.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/Identity/PluginIdentityResolver.cpp
)

target_include_directories(dcp_model_host
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_model_host
    PRIVATE
        dcp::brpc
        dcp::log
        dcp::identity
        dcp::plugin_sdk
        dcp::protocol
        dcp_plugin_registration
        dcp_plugin_execution
        dcp_plugin_result_json
        gflags::gflags
        nlohmann_json::nlohmann_json
        OpenSSL::Crypto
        SQLite::SQLite3
        ${CMAKE_DL_LIBS}
)

set_target_properties(dcp_model_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
