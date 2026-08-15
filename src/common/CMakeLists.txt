# common 负责沉淀跨模块共享能力，并按协议、配置、运行时支持与日志输出独立目标。
# 共享 proto 暂时统一编译到 dcp_protocol，避免重复链接符号。

link_libraries(dcp::warnings)

# ========== dcp::plugin_identity — 跨进程 Plugin 逻辑身份与派生键 ==========

add_library(dcp_plugin_identity STATIC Plugin/PluginIdentity.cpp)
add_library(dcp::plugin_identity ALIAS dcp_plugin_identity)
target_include_directories(dcp_plugin_identity PUBLIC ${PROJECT_SOURCE_DIR}/src)

# ========== Proto 编译模板 ==========
#
# dcp_compile_proto: 为单个 .proto 文件生成 .pb.cc/.pb.h 并设置变量供后续引用。
#
# 用法: dcp_compile_proto(<name> <proto_file>)
#   生成变量: DCP_<name>_PROTO_SRCS, DCP_<name>_PROTO_HDRS
#

macro(dcp_compile_proto _name _proto_file)
    set(_srcs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.cc")
    set(_hdrs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.h")
    set(DCP_${_name}_PROTO_SRCS "${_srcs}")
    set(DCP_${_name}_PROTO_HDRS "${_hdrs}")
    get_filename_component(_proto_dir "${_proto_file}" DIRECTORY)
    add_custom_command(
        OUTPUT "${_srcs}" "${_hdrs}"
        COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
                --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
                -I"${_proto_dir}"
                -I"${CMAKE_CURRENT_SOURCE_DIR}/Protocol"
                -I"${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common"
                -I"${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker"
                -I"${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin"
                "${_proto_file}"
        DEPENDS "${_proto_file}" ${ARGN}
        COMMENT "Generating ${_name}.pb from ${_name}.proto"
    )
endmacro()

# ========== 编译所有 proto 文件 ==========

dcp_compile_proto(plugin_runtime "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_runtime.proto")
dcp_compile_proto(plugin_descriptor "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/plugin_descriptor.proto")
dcp_compile_proto(worker_control "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/worker_control.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/plugin_descriptor.proto")
dcp_compile_proto(plugin_registration "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_registration.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/plugin_descriptor.proto")
dcp_compile_proto(operation_status "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/operation_status.proto")
dcp_compile_proto(worker_execution "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/worker_execution.proto")

# ========== V2 Proto：迁移期间只新增独立 target，不切换生产流量 ==========

dcp_compile_proto(common_v2 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v2.proto")
dcp_compile_proto(master_control_v2 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/master_control_v2.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v2.proto")
dcp_compile_proto(worker_execution_v2 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/worker_execution_v2.proto")
dcp_compile_proto(plugin_registration_v2
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_registration_v2.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v2.proto")
dcp_compile_proto(plugin_runtime_v2 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_runtime_v2.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v2.proto")

set(DCP_GENERATED_V2_PROTO_SOURCES
    ${DCP_common_v2_PROTO_SRCS}
    ${DCP_master_control_v2_PROTO_SRCS}
    ${DCP_worker_execution_v2_PROTO_SRCS}
    ${DCP_plugin_registration_v2_PROTO_SRCS}
    ${DCP_plugin_runtime_v2_PROTO_SRCS}
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_GENERATED_V2_PROTO_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

add_library(dcp_protocol_common_v2 STATIC ${DCP_common_v2_PROTO_SRCS})
target_include_directories(dcp_protocol_common_v2 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_common_v2 PUBLIC protobuf::libprotobuf)

add_library(dcp_protocol_master_v2 STATIC ${DCP_master_control_v2_PROTO_SRCS})
target_include_directories(dcp_protocol_master_v2 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_master_v2 PUBLIC dcp_protocol_common_v2 protobuf::libprotobuf)

add_library(dcp_protocol_worker_v2 STATIC
    ${DCP_worker_execution_v2_PROTO_SRCS}
    ${DCP_plugin_registration_v2_PROTO_SRCS}
)
target_include_directories(dcp_protocol_worker_v2 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_worker_v2 PUBLIC dcp_protocol_common_v2 protobuf::libprotobuf)

add_library(dcp_protocol_plugin_v2 STATIC ${DCP_plugin_runtime_v2_PROTO_SRCS})
target_include_directories(dcp_protocol_plugin_v2 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_plugin_v2 PUBLIC dcp_protocol_common_v2 protobuf::libprotobuf)

# ========== dcp::log — 基础日志组件（Log/Log.h 宏 + Log/LogConfig.{h,cpp} 配置/初始化） ==========
# 配置、框架进程与仓库内插件实现依赖它。
# Log.h 仅宏（轻依赖 spdlog+fmt）；LogConfig.cpp 封装配置/初始化（spdlog 内置 rotating_file_sink）。
# 依赖方向：上层模块 → log（基础组件），无倒置。
add_library(dcp_log STATIC Log/LogConfig.cpp)
add_library(dcp::log ALIAS dcp_log)
target_include_directories(dcp_log PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_log
    PUBLIC dcp::spdlog
    PRIVATE dcp_config
)

# ========== dcp::protocol — Master、Worker 与插件共享协议 ==========

set(DCP_GENERATED_PROTO_SOURCES
    ${DCP_plugin_runtime_PROTO_SRCS}
    ${DCP_plugin_descriptor_PROTO_SRCS}
    ${DCP_worker_control_PROTO_SRCS}
    ${DCP_plugin_registration_PROTO_SRCS}
    ${DCP_operation_status_PROTO_SRCS}
    ${DCP_worker_execution_PROTO_SRCS}
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_GENERATED_PROTO_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

add_library(dcp_protocol STATIC
    ${DCP_GENERATED_PROTO_SOURCES}
)
add_library(dcp::protocol ALIAS dcp_protocol)

target_include_directories(dcp_protocol
    PUBLIC
        ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(dcp_protocol PUBLIC protobuf::libprotobuf)

# ========== dcp::protocol_validation — 跨边界协议字段校验 ==========

add_library(dcp_protocol_validation STATIC
    Protocol/PluginDescriptorValidation.h
    Protocol/PluginDescriptorValidation.cpp
    Protocol/ProtocolValidation.h
    Protocol/ProtocolValidation.cpp
    Protocol/StructJson.cpp
)
add_library(dcp::protocol_validation ALIAS dcp_protocol_validation)
target_include_directories(dcp_protocol_validation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_protocol_validation PUBLIC dcp::protocol)

# ========== dcp::config — 类型安全配置与 YAML 加载 ==========

add_library(dcp_config STATIC
    Config/YamlReader.cpp
)
add_library(dcp::config ALIAS dcp_config)

target_include_directories(dcp_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_config
    PUBLIC dcp::yaml_cpp
)

# ========== dcp::net — 固定 endpoint 解析与校验 ==========

add_library(dcp_net STATIC Net/Endpoint.cpp)
add_library(dcp::net ALIAS dcp_net)
target_include_directories(dcp_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# ========== dcp::identity - UUID 生成与校验（stduuid 适配） ==========
# 业务代码只依赖 Identity/Uuid.h；第三方 stduuid 仅出现在 Identity/Uuid.cpp（PRIVATE），
# 不渗透业务层。接口名与 namespace 保持与旧 Base/Uuid.h 一致，namespace 迁移留待 R11。
add_library(dcp_identity STATIC Identity/Uuid.cpp)
add_library(dcp::identity ALIAS dcp_identity)
target_include_directories(dcp_identity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_identity PRIVATE stduuid::stduuid)
