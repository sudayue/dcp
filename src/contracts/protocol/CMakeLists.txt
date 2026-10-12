# 跨 Platform/插件的线上合同，与纯 C++ 值目标独立。
dcp_compile_proto(task_stream_v9 "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v9.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto" "${CMAKE_CURRENT_SOURCE_DIR}/execution_v9.proto")
dcp_add_protocol_library(dcp_protocol_task_stream_v9 SOURCES ${DCP_task_stream_v9_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v9)

dcp_compile_proto(common_v9 "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto")
dcp_compile_proto(execution_v9 "${CMAKE_CURRENT_SOURCE_DIR}/execution_v9.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto")
dcp_add_protocol_library(dcp_protocol_common_v9
    SOURCES ${DCP_common_v9_PROTO_SRCS} ${DCP_execution_v9_PROTO_SRCS})

dcp_compile_proto(task_v9 "${CMAKE_CURRENT_SOURCE_DIR}/task_v9.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v9.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v9.proto")
dcp_add_protocol_library(dcp_protocol_task_v9 SOURCES ${DCP_task_v9_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v9 dcp_protocol_task_stream_v9)
dcp_compile_proto(plugin_registration_v9 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_v9.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_v9 SOURCES ${DCP_plugin_registration_v9_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v9)
dcp_compile_proto(plugin_runtime_v9 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_runtime_v9.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v9.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v9.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_stream_v9.proto")
dcp_add_protocol_library(dcp_protocol_plugin_v9 SOURCES ${DCP_plugin_runtime_v9_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v9 dcp_protocol_task_stream_v9)
