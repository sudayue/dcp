# common 负责沉淀跨模块共享能力，输出静态库供 master/worker 复用。
# 所有 proto 文件在本层统一编译，避免重复链接符号。
find_package(Protobuf REQUIRED)

# scheduler.proto: 统一调度服务定义（合并原 common.proto, master_rpc.proto, worker_rpc.proto）
set(DCP_SCHEDULER_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/scheduler.proto")
protobuf_generate_cpp(DCP_SCHEDULER_PROTO_SRCS DCP_SCHEDULER_PROTO_HDRS ${DCP_SCHEDULER_PROTO})
set(DCP_PLUGIN_RUNTIME_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/plugin_runtime.proto")
protobuf_generate_cpp(DCP_PLUGIN_RUNTIME_PROTO_SRCS DCP_PLUGIN_RUNTIME_PROTO_HDRS ${DCP_PLUGIN_RUNTIME_PROTO})

add_library(dcp_common STATIC
    model/JobModel.cpp
    cleanup/ResultCleanup.cpp
    plugin/PluginManifest.cpp
    plugin/PluginProcessLauncher.cpp
    plugin/PluginRuntimeManager.cpp
    ${DCP_SCHEDULER_PROTO_SRCS}
    ${DCP_PLUGIN_RUNTIME_PROTO_SRCS}
)

# include 路径说明：
# - 当前目录用于支持 #include "model/JobModel.h" 等相对 common 的写法。
# - third_party include 统一透传给依赖方，避免重复配置。
target_include_directories(dcp_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
)

# third_party 头文件作为 SYSTEM include，引入时不传播三方告警。
target_include_directories(dcp_common
    SYSTEM
    PUBLIC
        ${DCP_THIRD_PARTY_INCLUDE}
        ${Protobuf_INCLUDE_DIRS}
)

# protobuf 运行时符号由 dcp_common 统一提供，调用方仅需链接 dcp_common。
# brpc 用于 Stream 通信
target_link_libraries(dcp_common
    PUBLIC
        ${Protobuf_LIBRARIES}
        ${DCP_BRPC_LIB}
        ${PROJECT_SOURCE_DIR}/third_party/lib/${DCP_TARGET_ARCH}/yaml-cpp/libyaml-cpp.so
)
