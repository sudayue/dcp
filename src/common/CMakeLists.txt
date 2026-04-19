# common 负责沉淀跨模块共享能力，输出静态库供 master/worker 复用。
# 所有 proto 文件在本层统一编译，避免重复链接符号。

# scheduler.proto: 统一调度服务定义（合并原 common.proto, master_rpc.proto, worker_rpc.proto）
set(DCP_SCHEDULER_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/scheduler.proto")
set(DCP_SCHEDULER_PROTO_SRCS "${CMAKE_CURRENT_BINARY_DIR}/proto/scheduler.pb.cc")
set(DCP_SCHEDULER_PROTO_HDRS "${CMAKE_CURRENT_BINARY_DIR}/proto/scheduler.pb.h")
add_custom_command(
    OUTPUT "${DCP_SCHEDULER_PROTO_SRCS}" "${DCP_SCHEDULER_PROTO_HDRS}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/proto"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS} --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" -I"${CMAKE_CURRENT_SOURCE_DIR}" -I"${CMAKE_SOURCE_DIR}/src" "${DCP_SCHEDULER_PROTO}"
    DEPENDS "${DCP_SCHEDULER_PROTO}"
    COMMENT "Generating scheduler.pb from scheduler.proto"
)

set(DCP_PLUGIN_RUNTIME_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/plugin_runtime.proto")
set(DCP_PLUGIN_RUNTIME_PROTO_SRCS "${CMAKE_CURRENT_BINARY_DIR}/proto/plugin_runtime.pb.cc")
set(DCP_PLUGIN_RUNTIME_PROTO_HDRS "${CMAKE_CURRENT_BINARY_DIR}/proto/plugin_runtime.pb.h")
add_custom_command(
    OUTPUT "${DCP_PLUGIN_RUNTIME_PROTO_SRCS}" "${DCP_PLUGIN_RUNTIME_PROTO_HDRS}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/proto"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS} --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" -I"${CMAKE_CURRENT_SOURCE_DIR}" -I"${CMAKE_SOURCE_DIR}/src" "${DCP_PLUGIN_RUNTIME_PROTO}"
    DEPENDS "${DCP_PLUGIN_RUNTIME_PROTO}"
    COMMENT "Generating plugin_runtime.pb from plugin_runtime.proto"
)

# MasterHttp.proto: Master HTTP/RPC 服务定义，Master 和 Worker 共用
set(DCP_MASTER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/MasterHttp.proto")
set(DCP_MASTER_HTTP_PROTO_SRCS "${CMAKE_CURRENT_BINARY_DIR}/proto/MasterHttp.pb.cc")
set(DCP_MASTER_HTTP_PROTO_HDRS "${CMAKE_CURRENT_BINARY_DIR}/proto/MasterHttp.pb.h")
add_custom_command(
    OUTPUT "${DCP_MASTER_HTTP_PROTO_SRCS}" "${DCP_MASTER_HTTP_PROTO_HDRS}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/proto"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS} --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" -I"${CMAKE_CURRENT_SOURCE_DIR}" -I"${CMAKE_SOURCE_DIR}/src" "${DCP_MASTER_HTTP_PROTO}"
    DEPENDS "${DCP_MASTER_HTTP_PROTO}"
    COMMENT "Generating MasterHttp.pb from MasterHttp.proto"
)

add_library(dcp_common STATIC
    model/JobModel.cpp
    cleanup/ResultCleanup.cpp
    plugin/PluginManifest.cpp
    plugin/PluginProcessLauncher.cpp
    plugin/PluginRuntimeManager.cpp
    plugin/PluginRuntimeInProcess.cpp
    algorithm/AlgorithmRegistry.cpp
    executor/LocalJobExecutor.cpp
    ${DCP_SCHEDULER_PROTO_SRCS}
    ${DCP_PLUGIN_RUNTIME_PROTO_SRCS}
    ${DCP_MASTER_HTTP_PROTO_SRCS}
)

# include 路径说明：
# - 当前目录用于支持 #include "model/JobModel.h" 等相对 common 的写法。
# - proto目录用于支持 #include "plugin_runtime.pb.h" 等生成的头文件。
target_include_directories(dcp_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/proto
)

target_link_libraries(dcp_common
    PUBLIC
        dcp_external_includes
        protobuf::libprotobuf
        dcp::brpc
        dcp::yaml_cpp
)
