# 跨 Platform/插件的线上合同，与纯 C++ 值目标独立。
dcp_compile_proto(task_stream_v8 "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v8.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto" "${CMAKE_CURRENT_SOURCE_DIR}/execution_v8.proto")
dcp_add_protocol_library(dcp_protocol_task_stream_v8 SOURCES ${DCP_task_stream_v8_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v8)

dcp_compile_proto(common_v8 "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto")
dcp_compile_proto(execution_v8 "${CMAKE_CURRENT_SOURCE_DIR}/execution_v8.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto")
dcp_add_protocol_library(dcp_protocol_common_v8
    SOURCES ${DCP_common_v8_PROTO_SRCS} ${DCP_execution_v8_PROTO_SRCS})

dcp_compile_proto(task_v8 "${CMAKE_CURRENT_SOURCE_DIR}/task_v8.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v8.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v8.proto")
dcp_add_protocol_library(dcp_protocol_task_v8 SOURCES ${DCP_task_v8_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v8 dcp_protocol_task_stream_v8)
dcp_compile_proto(plugin_registration_v8 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_v8.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_v8 SOURCES ${DCP_plugin_registration_v8_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v8)
dcp_compile_proto(plugin_runtime_v8 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_runtime_v8.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v8.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v8.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v8.proto")
dcp_add_protocol_library(dcp_protocol_plugin_v8 SOURCES ${DCP_plugin_runtime_v8_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v8 dcp_protocol_task_stream_v8)
