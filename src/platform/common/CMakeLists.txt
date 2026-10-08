# common 负责沉淀跨模块共享能力，并按协议、配置、运行时支持与日志输出独立目标。
# 通用执行 proto 与声学业务 proto 分别生成，平台不链接声学业务类型。

link_libraries(dcp::warnings)

# ========== dcp::execution_contract — 统一内部执行合同与 Plugin 派生路由 ==========

add_library(dcp_plugin_identity STATIC
    Execution/ExecutionContract.cpp
    Plugin/PluginDescriptor.cpp
)
add_library(dcp::execution_contract ALIAS dcp_plugin_identity)
add_library(dcp::plugin_identity ALIAS dcp_plugin_identity)
target_include_directories(dcp_plugin_identity PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${CMAKE_CURRENT_SOURCE_DIR})

add_library(dcp_data_core STATIC Data/core/DataReference.cpp)
target_link_libraries(dcp_data_core PUBLIC dcp::execution_contract PRIVATE dcp::identity)
add_library(dcp_data_runtime STATIC Data/runtime/BlobStore.cpp Data/runtime/DataDigest.cpp
    Data/runtime/ProducerDataStore.cpp)
target_link_libraries(dcp_data_runtime PUBLIC dcp_data_core PRIVATE dcp::identity dcp::log OpenSSL::Crypto)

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

# ========== V3 Proto：统一描述与有长度的业务字节 ==========

dcp_compile_proto(common_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v3.proto")
dcp_compile_proto(execution_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v3.proto")
dcp_compile_proto(master_control_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/master_control_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v3.proto")
dcp_compile_proto(worker_execution_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/MasterWorker/worker_execution_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v3.proto")
dcp_compile_proto(plugin_registration_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_registration_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v3.proto")
dcp_compile_proto(plugin_runtime_v3 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/WorkerPlugin/plugin_runtime_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v3.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v3.proto")

set(DCP_GENERATED_V3_PROTO_SOURCES
    ${DCP_common_v3_PROTO_SRCS} ${DCP_execution_v3_PROTO_SRCS} ${DCP_master_control_v3_PROTO_SRCS}
    ${DCP_worker_execution_v3_PROTO_SRCS} ${DCP_plugin_registration_v3_PROTO_SRCS}
    ${DCP_plugin_runtime_v3_PROTO_SRCS})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_GENERATED_V3_PROTO_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
add_library(dcp_protocol_common_v3 STATIC ${DCP_common_v3_PROTO_SRCS} ${DCP_execution_v3_PROTO_SRCS})
target_include_directories(dcp_protocol_common_v3 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_common_v3 PUBLIC protobuf::libprotobuf)
add_library(dcp_protocol_master_v3 STATIC ${DCP_master_control_v3_PROTO_SRCS})
target_include_directories(dcp_protocol_master_v3 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_master_v3 PUBLIC dcp_protocol_common_v3)
add_library(dcp_protocol_worker_v3 STATIC ${DCP_worker_execution_v3_PROTO_SRCS} ${DCP_plugin_registration_v3_PROTO_SRCS})
target_include_directories(dcp_protocol_worker_v3 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_worker_v3 PUBLIC dcp_protocol_common_v3)
add_library(dcp_protocol_plugin_v3 STATIC ${DCP_plugin_runtime_v3_PROTO_SRCS})
target_include_directories(dcp_protocol_plugin_v3 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_plugin_v3 PUBLIC dcp_protocol_common_v3)
set_target_properties(dcp_protocol_common_v3 dcp_protocol_master_v3 dcp_protocol_worker_v3 dcp_protocol_plugin_v3
    PROPERTIES CXX_CLANG_TIDY "")

# v4 迁移合同独立生成、验证；生产适配器切换前不混用 v3 与 v4 字段。
dcp_compile_proto(common_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto")
dcp_compile_proto(execution_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto")
add_library(dcp_protocol_common_v4 STATIC ${DCP_common_v4_PROTO_SRCS} ${DCP_execution_v4_PROTO_SRCS})
target_include_directories(dcp_protocol_common_v4 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_common_v4 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_protocol_common_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_common_v4_PROTO_SRCS} ${DCP_execution_v4_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
dcp_compile_proto(data_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/data_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v4.proto")
add_library(dcp_protocol_data_v4 STATIC ${DCP_data_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_data_v4 PUBLIC dcp_protocol_common_v4)
set_target_properties(dcp_protocol_data_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_data_v4_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
add_library(dcp_execution_v4_codec STATIC Protocol/ExecutionV4Codec.cpp)
target_link_libraries(dcp_execution_v4_codec PUBLIC dcp::execution_contract dcp_protocol_common_v4 dcp_data_core
    PRIVATE dcp::identity dcp::net)

add_library(dcp_data_rpc STATIC Data/rpc/DataRpc.cpp Data/rpc/DataClient.cpp)
target_link_libraries(dcp_data_rpc PUBLIC dcp_data_runtime dcp_protocol_data_v4
    PRIVATE dcp_execution_v4_codec dcp::brpc dcp::identity dcp::net dcp::log)

# 生产节点与插件只注册 v4 服务；v3 codec 暂作为迁移对照消费者保留。
dcp_compile_proto(node_control_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Node/node_control_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto")
dcp_compile_proto(node_execution_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Node/node_execution_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v4.proto")
dcp_compile_proto(plugin_registration_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Node/plugin_registration_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto")
dcp_compile_proto(plugin_runtime_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Plugin/plugin_runtime_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v4.proto")
dcp_compile_proto(task_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Node/task_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/common_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Common/execution_v4.proto")
add_library(dcp_protocol_task_v4 STATIC ${DCP_task_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_task_v4 PUBLIC dcp_protocol_common_v4)
set_target_properties(dcp_protocol_task_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_task_v4_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
add_library(dcp_task_client STATIC Protocol/SubtaskClient.cpp)
target_link_libraries(dcp_task_client PUBLIC dcp::execution_contract
    PRIVATE dcp_protocol_task_v4 dcp_execution_v4_codec dcp::brpc dcp::identity dcp::net dcp::log)
target_link_libraries(dcp_task_client PRIVATE dcp_execution_control_client)
add_library(dcp_execution_control_client STATIC Protocol/ExecutionControlClient.cpp)
target_link_libraries(dcp_execution_control_client PUBLIC dcp::execution_contract
    PRIVATE dcp_protocol_task_v4 dcp_protocol_node_v4 dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp::brpc dcp::net dcp::warnings)
add_library(dcp_protocol_node_v4 STATIC ${DCP_node_control_v4_PROTO_SRCS} ${DCP_node_execution_v4_PROTO_SRCS}
    ${DCP_plugin_registration_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_node_v4 PUBLIC dcp_protocol_common_v4)
add_library(dcp_protocol_plugin_v4 STATIC ${DCP_plugin_runtime_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_plugin_v4 PUBLIC dcp_protocol_common_v4)
set_target_properties(dcp_protocol_node_v4 dcp_protocol_plugin_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_node_control_v4_PROTO_SRCS} ${DCP_node_execution_v4_PROTO_SRCS}
        ${DCP_plugin_registration_v4_PROTO_SRCS} ${DCP_plugin_runtime_v4_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

add_library(dcp_execution_rpc_codec STATIC Protocol/ExecutionV3Codec.cpp)
add_library(dcp::execution_rpc_codec ALIAS dcp_execution_rpc_codec)
target_include_directories(dcp_execution_rpc_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_execution_rpc_codec
    PUBLIC dcp::execution_contract dcp_protocol_common_v3
    PRIVATE dcp::identity)

# 声场业务消息在公共协议入口生成，平台转发目标不链接此业务目标。
dcp_compile_proto(acoustic_section_v1 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Acoustic/acoustic_section_v1.proto")
dcp_compile_proto(acoustic_calculation_v1 "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Acoustic/acoustic_calculation_v1.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/Acoustic/acoustic_section_v1.proto")
add_library(dcp_protocol_acoustic_v1 SHARED ${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS})
target_include_directories(dcp_protocol_acoustic_v1 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_acoustic_v1 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_protocol_acoustic_v1 PROPERTIES CXX_CLANG_TIDY "" POSITION_INDEPENDENT_CODE ON
    VERSION 1.0.0 SOVERSION 1 INSTALL_RPATH "$ORIGIN")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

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
set_target_properties(dcp_identity PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(dcp::identity ALIAS dcp_identity)
target_include_directories(dcp_identity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_identity PRIVATE stduuid::stduuid)

# 运维只读工具通过同一 v3 Probe 获取真实实例和运行计数。
add_executable(dcp_plugin_probe Protocol/PluginProbeMain.cpp)
target_link_libraries(dcp_plugin_probe PRIVATE dcp_execution_v4_codec dcp_protocol_plugin_v4
    dcp::brpc dcp::net dcp::identity nlohmann_json::nlohmann_json)

# 声场业务消息与协议适配；数值合同目标由后续 modules 装配，不反向传播 protobuf。
add_library(dcp_acoustic_codec STATIC Protocol/Acoustic/SectionCodec.cpp)
target_include_directories(dcp_acoustic_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_acoustic_codec PUBLIC dcp_acoustic_contract PRIVATE dcp_protocol_acoustic_v1 dcp::warnings)
set_target_properties(dcp_acoustic_codec PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

add_library(dcp_acoustic_request_codec STATIC Protocol/Acoustic/CalculationJson.cpp)
target_include_directories(dcp_acoustic_request_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_acoustic_request_codec PUBLIC dcp_acoustic_contract
    PRIVATE nlohmann_json::nlohmann_json dcp::warnings)

add_library(dcp_acoustic_result_codec STATIC Protocol/Acoustic/CalculationCodec.cpp)
target_include_directories(dcp_acoustic_result_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_acoustic_result_codec PUBLIC dcp_acoustic_contract
    PRIVATE dcp_acoustic_codec dcp_protocol_acoustic_v1 dcp::warnings)
