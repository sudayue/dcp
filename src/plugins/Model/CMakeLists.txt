# dcp_model_host - ZIP 算法包（函数指针 + JSON in/out）单模型宿主
#
# 直接编译 ModelLoader 进本可执行文件（不再单独成 libdcp_model_loader.so、不经 dlopen），
# 由 ModelLoader::Load 内部 dlopen(RTLD_NOW | RTLD_LOCAL) 加载第三方预编译算法 .so，
# 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
# plugin_id 由 ModelRegistry 只读查询插件权威数据库（plugin.db，SQLite）得到。
# 当前固定 brpc 构建。
# TODO(gRPC): 增加构建选项（-DDCP_RPC_BACKEND=grpc），切换 proto 代码生成与链接库。

add_executable(dcp_model_host
    ModelHostMain.cpp
    ModelHostService.cpp
    Registration/RegistrationHelper.cpp
    Runtime/ModelLoader.cpp
    Runtime/ModelExecutionRuntime.cpp
    Package/ModelPackageParser.cpp
    Package/SharedLibraryHandle.cpp
    Registry/ModelRegistry.cpp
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
