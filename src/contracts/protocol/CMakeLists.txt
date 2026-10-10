# 跨 Platform/插件的线上合同，与纯 C++ 值目标独立。
dcp_compile_proto(common_v6 "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_compile_proto(execution_v6 "${CMAKE_CURRENT_SOURCE_DIR}/execution_v6.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_add_protocol_library(dcp_protocol_common_v6
    SOURCES ${DCP_common_v6_PROTO_SRCS} ${DCP_execution_v6_PROTO_SRCS})

dcp_compile_proto(data_v6 "${CMAKE_CURRENT_SOURCE_DIR}/data_v6.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v6.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_add_protocol_library(dcp_protocol_data_v6 SOURCES ${DCP_data_v6_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v6)
dcp_compile_proto(task_v6 "${CMAKE_CURRENT_SOURCE_DIR}/task_v6.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v6.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_add_protocol_library(dcp_protocol_task_v6 SOURCES ${DCP_task_v6_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v6)
dcp_compile_proto(plugin_registration_v6 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_v6.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_v6 SOURCES ${DCP_plugin_registration_v6_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v6)
dcp_compile_proto(plugin_runtime_v6 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_runtime_v6.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_v6.proto" "${CMAKE_CURRENT_SOURCE_DIR}/common_v6.proto")
dcp_add_protocol_library(dcp_protocol_plugin_v6 SOURCES ${DCP_plugin_runtime_v6_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_common_v6)
