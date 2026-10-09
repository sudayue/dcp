# 通用跨进程协议；不链接 Platform、插件宿主或声学实现。
# 正式平台协议仅生成 v4。
dcp_compile_proto(common_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto")
dcp_compile_proto(execution_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Common/execution_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto")
add_library(dcp_protocol_common_v4 STATIC ${DCP_common_v4_PROTO_SRCS} ${DCP_execution_v4_PROTO_SRCS})
target_include_directories(dcp_protocol_common_v4 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_common_v4 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_protocol_common_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_common_v4_PROTO_SRCS} ${DCP_execution_v4_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
dcp_compile_proto(data_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Common/data_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/execution_v4.proto")
add_library(dcp_protocol_data_v4 STATIC ${DCP_data_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_data_v4 PUBLIC dcp_protocol_common_v4)
set_target_properties(dcp_protocol_data_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_data_v4_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
# 生产节点与插件使用同一 v4 执行消息。
dcp_compile_proto(node_control_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Node/node_control_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto")
dcp_compile_proto(node_execution_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Node/node_execution_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/execution_v4.proto")
dcp_compile_proto(plugin_registration_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Node/plugin_registration_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto")
dcp_compile_proto(plugin_runtime_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Plugin/plugin_runtime_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/execution_v4.proto")
dcp_compile_proto(task_v4 "${CMAKE_CURRENT_SOURCE_DIR}/Node/task_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/common_v4.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/execution_v4.proto")
add_library(dcp_protocol_task_v4 STATIC ${DCP_task_v4_PROTO_SRCS})
target_link_libraries(dcp_protocol_task_v4 PUBLIC dcp_protocol_common_v4)
set_target_properties(dcp_protocol_task_v4 PROPERTIES CXX_CLANG_TIDY "")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_task_v4_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()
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

add_library(dcp_execution_codec STATIC ExecutionV4Codec.cpp)
target_include_directories(dcp_execution_codec PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_execution_codec PUBLIC dcp_execution_contract dcp_protocol_common_v4 PRIVATE dcp::net dcp::identity dcp::warnings)

add_library(dcp_execution_client STATIC TaskInvocationClient.cpp ExecutionControlClient.cpp ExecutionTransportFailure.cpp TaskInvocationRpcSupport.cpp)
target_link_libraries(dcp_execution_client PUBLIC dcp_execution_contract PRIVATE dcp_execution_codec dcp_protocol_task_v4 dcp_protocol_node_v4 dcp_protocol_plugin_v4 dcp::brpc dcp::identity dcp::net dcp::log dcp::warnings)
