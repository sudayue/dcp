# common 负责沉淀跨模块共享能力，输出静态库供 master/worker 复用。
# 所有 proto 文件在本层统一编译，避免重复链接符号。

# ========== Proto 编译模板 ==========
#
# dcp_compile_proto: 为单个 .proto 文件生成 .pb.cc/.pb.h 并设置变量供后续引用。
#
# 用法: dcp_compile_proto(<name> <proto_file>)
#   生成变量: DCP_<name>_PROTO_SRCS, DCP_<name>_PROTO_HDRS
#
macro(dcp_compile_proto _name _proto_file)
    set(_srcs "${CMAKE_CURRENT_BINARY_DIR}/proto/${_name}.pb.cc")
    set(_hdrs "${CMAKE_CURRENT_BINARY_DIR}/proto/${_name}.pb.h")
    set(DCP_${_name}_PROTO_SRCS "${_srcs}")
    set(DCP_${_name}_PROTO_HDRS "${_hdrs}")
    add_custom_command(
        OUTPUT "${_srcs}" "${_hdrs}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/proto"
        COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
                --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
                -I"${CMAKE_CURRENT_SOURCE_DIR}"
                -I"${CMAKE_SOURCE_DIR}/src"
                -I"${CMAKE_SOURCE_DIR}/third_party/include"
                -I"${CMAKE_SOURCE_DIR}/plugins/bellhop/proto"
                "${_proto_file}"
        DEPENDS "${_proto_file}"
        COMMENT "Generating ${_name}.pb from ${_name}.proto"
    )
endmacro()

# ========== 编译所有 proto 文件 ==========

dcp_compile_proto(scheduler "${CMAKE_CURRENT_SOURCE_DIR}/proto/scheduler.proto")
dcp_compile_proto(plugin_runtime "${CMAKE_CURRENT_SOURCE_DIR}/proto/plugin_runtime.proto")
dcp_compile_proto(MasterHttp "${CMAKE_CURRENT_SOURCE_DIR}/proto/MasterHttp.proto")
set(DCP_bellhop_algo_PROTO_SRCS "${CMAKE_CURRENT_BINARY_DIR}/bellhop_algo.pb.cc")
set(DCP_bellhop_algo_PROTO_HDRS "${CMAKE_CURRENT_BINARY_DIR}/bellhop_algo.pb.h")
add_custom_command(
    OUTPUT "${DCP_bellhop_algo_PROTO_SRCS}" "${DCP_bellhop_algo_PROTO_HDRS}"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
            --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
            -I"${CMAKE_CURRENT_SOURCE_DIR}"
            -I"${CMAKE_SOURCE_DIR}/src"
            -I"${CMAKE_SOURCE_DIR}/third_party/include"
            -I"${CMAKE_SOURCE_DIR}/plugins/bellhop/proto"
            "${CMAKE_SOURCE_DIR}/plugins/bellhop/proto/bellhop_algo.proto"
    DEPENDS "${CMAKE_SOURCE_DIR}/plugins/bellhop/proto/bellhop_algo.proto"
    COMMENT "Generating bellhop_algo.pb from bellhop_algo.proto"
)

# ========== 构建静态库 ==========

add_library(dcp_common STATIC
    model/JobModel.cpp
    cleanup/ResultCleanup.cpp
    plugin/PluginManifest.cpp
    plugin/PluginProcessLauncher.cpp
    plugin/PluginRuntimeManager.cpp
    plugin/PluginRuntimeInProcess.cpp
    algorithm/AlgorithmRegistry.cpp
    executor/LocalJobExecutor.cpp
    executor/RpcJobExecutor.cpp
    metrics/Metrics.cpp
    ${DCP_scheduler_PROTO_SRCS}
    ${DCP_plugin_runtime_PROTO_SRCS}
    ${DCP_MasterHttp_PROTO_SRCS}
    ${DCP_bellhop_algo_PROTO_SRCS}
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
