# 公共跨进程合同：消息只依赖消息，服务按功能独立生成。
dcp_compile_proto(execution_types_v10 "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto")
dcp_add_protocol_library(dcp_protocol_execution_types_v10 SOURCES ${DCP_execution_types_v10_PROTO_SRCS})

dcp_compile_proto(plugin_registration_messages_v10 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_messages_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_messages_v10 SOURCES ${DCP_plugin_registration_messages_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10)

dcp_compile_proto(plugin_registration_v10 "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_messages_v10.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_v10 SOURCES ${DCP_plugin_registration_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_plugin_registration_messages_v10)

dcp_compile_proto(task_execution_messages_v10 "${CMAKE_CURRENT_SOURCE_DIR}/task_execution_messages_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto")
dcp_add_protocol_library(dcp_protocol_task_execution_messages_v10 SOURCES ${DCP_task_execution_messages_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10)

dcp_compile_proto(task_execution_v10 "${CMAKE_CURRENT_SOURCE_DIR}/task_execution_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_execution_messages_v10.proto")
dcp_add_protocol_library(dcp_protocol_task_execution_v10 SOURCES ${DCP_task_execution_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10 dcp_protocol_task_execution_messages_v10)

dcp_compile_proto(task_lifecycle_messages_v10 "${CMAKE_CURRENT_SOURCE_DIR}/task_lifecycle_messages_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto")
dcp_add_protocol_library(dcp_protocol_task_lifecycle_messages_v10 SOURCES ${DCP_task_lifecycle_messages_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10)

dcp_compile_proto(task_lifecycle_v10 "${CMAKE_CURRENT_SOURCE_DIR}/task_lifecycle_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto" "${CMAKE_CURRENT_SOURCE_DIR}/task_lifecycle_messages_v10.proto")
dcp_add_protocol_library(dcp_protocol_task_lifecycle_v10 SOURCES ${DCP_task_lifecycle_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10 dcp_protocol_task_lifecycle_messages_v10)

dcp_compile_proto(workflow_messages_v10 "${CMAKE_CURRENT_SOURCE_DIR}/workflow_messages_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto")
dcp_add_protocol_library(dcp_protocol_workflow_messages_v10 SOURCES ${DCP_workflow_messages_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10)

dcp_compile_proto(workflow_v10 "${CMAKE_CURRENT_SOURCE_DIR}/workflow_v10.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types_v10.proto" "${CMAKE_CURRENT_SOURCE_DIR}/workflow_messages_v10.proto")
dcp_add_protocol_library(dcp_protocol_workflow_v10 SOURCES ${DCP_workflow_v10_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types_v10 dcp_protocol_workflow_messages_v10)
