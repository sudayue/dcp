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
# ========== 构建静态库 ==========

add_library(dcp_common STATIC
    plugin/BenchmarkCatalog.cpp
    plugin/PluginManifest.cpp
    plugin/PluginMainHelper.cpp
    plugin/PluginUtils.cpp
    plugin/PluginMetaStore.cpp
    plugin/PluginWatcher.cpp
    plugin/runtime/PluginRuntimeDylib.cpp
    algorithm/AlgorithmRegistry.cpp
    executor/LocalJobExecutor.cpp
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
        ${OpenSSL_Crypto_LIBRARY}
        ${CMAKE_DL_LIBS}
)

# C++11 兼容：GCC 的 <experimental/filesystem> 需要链接 libstdc++fs
# Clang 使用 libc++ 则不需要（libc++ 自带 <experimental/filesystem>）
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_libraries(dcp_common PUBLIC stdc++fs)
endif()

# 通用插件 wrapper .so — 编译一次，所有运行时加载的插件共用
# 包含 DylibLoader.cpp 使其自举：GenericDylibPlugin::Initialize() 内调用 SafeDlopen
# 无需宿主进程导出符号
add_library(dcp_generic_plugin SHARED
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin/GenericDylibPlugin.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin/DylibLoader.cpp
)
target_include_directories(dcp_generic_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/third_party/include
)
target_link_libraries(dcp_generic_plugin PRIVATE
    dcp::plugin_sdk
    dcp::brpc
    ${CMAKE_DL_LIBS}
)
target_compile_options(dcp_generic_plugin PRIVATE -Wno-error)
set_target_properties(dcp_generic_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
)
