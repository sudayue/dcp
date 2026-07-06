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
                "${_proto_file}"
        DEPENDS "${_proto_file}"
        COMMENT "Generating ${_name}.pb from ${_name}.proto"
    )
endmacro()

# ========== 编译所有 proto 文件 ==========

dcp_compile_proto(scheduler "${CMAKE_CURRENT_SOURCE_DIR}/proto/scheduler.proto")
dcp_compile_proto(plugin_runtime "${CMAKE_CURRENT_SOURCE_DIR}/proto/plugin_runtime.proto")
dcp_compile_proto(MasterHttp "${CMAKE_CURRENT_SOURCE_DIR}/proto/MasterHttp.proto")
dcp_compile_proto(plugin_registry "${CMAKE_CURRENT_SOURCE_DIR}/proto/plugin_registry.proto")
# ========== dcp::log — 基础日志组件（log/Log.h 宏 + log/LogConfig.{h,cpp} 配置/轮转） ==========
# 框架（dcp_common）与插件 SDK（dcp::plugin_sdk）都依赖它；插件经 SDK 获得。
# Log.h 仅宏（轻依赖 spdlog+fmt）；LogConfig.cpp 封装配置/轮转/gzip 归档（spdlog sinks）。
# 归档压缩由编译期决定：链接了 zlib 则定义 DCP_LOG_GZIP_ENABLED，归档 .gz；否则明文轮转。
# 依赖方向：common / plugin_sdk → log（基础组件），无倒置。
add_library(dcp_log STATIC log/LogConfig.cpp)
add_library(dcp::log ALIAS dcp_log)
target_include_directories(dcp_log PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_log PUBLIC dcp::spdlog)
if(TARGET ZLIB::ZLIB)
    target_link_libraries(dcp_log PRIVATE ZLIB::ZLIB)
    target_compile_definitions(dcp_log PRIVATE DCP_LOG_GZIP_ENABLED)
endif()

# ========== 构建静态库 ==========

add_library(dcp_common STATIC
    executor/RpcJobExecutor.cpp
    config/ConfigLoader.cpp
    ${DCP_scheduler_PROTO_SRCS}
    ${DCP_plugin_runtime_PROTO_SRCS}
    ${DCP_MasterHttp_PROTO_SRCS}
    ${DCP_plugin_registry_PROTO_SRCS}
)

# include 路径说明：
# - 当前目录用于支持 #include "JobModel.h" 等相对 common 的写法。
# - proto目录用于支持 #include "plugin_runtime.pb.h" 等生成的头文件。
# - src 根目录用于支持 #include "plugin/xxx.h" 解析到 src/plugin/（插件 SDK 头单一事实源）。
target_include_directories(dcp_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/proto
)

target_link_libraries(dcp_common
    PUBLIC
        dcp_external_includes
        protobuf::libprotobuf
        dcp::brpc
        dcp::yaml_cpp
        dcp::log
        OpenSSL::Crypto
        ${CMAKE_DL_LIBS}
)
