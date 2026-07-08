# dcp_model_manager — ZIP 算法包（函数指针 + JSON in/out）专属宿主
#
# dlopen RTLD_LOCAL 加载 libdcp_model_loader.so → ModelLoader 实例，
# 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
# 当前固定 brpc 构建。
# TODO(gRPC): 增加构建选项（-DDCP_RPC_BACKEND=grpc），切换 proto 代码生成与链接库。

add_executable(dcp_model_manager
    ModelManagerMain.cpp
    ModelManagerService.cpp
    RegistrationHelper.cpp
)

target_include_directories(dcp_model_manager
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_model_manager
    PRIVATE
        dcp_common
        gflags::gflags
        dl
)

set_target_properties(dcp_model_manager PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
