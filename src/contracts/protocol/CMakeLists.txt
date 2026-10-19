# 公共线上合同按功能生成；共享类型独立，登记消息供内部节点报告复用。
dcp_compile_proto(execution_types "${CMAKE_CURRENT_SOURCE_DIR}/execution_types.proto")
dcp_add_protocol_library(dcp_protocol_execution_types SOURCES ${DCP_execution_types_PROTO_SRCS})

dcp_compile_proto(plugin_registration_messages "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_messages.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_messages
    SOURCES
        ${DCP_plugin_registration_messages_PROTO_SRCS}
    DEPENDENCIES
        dcp_protocol_execution_types
)

dcp_compile_proto(plugin_registration_service "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_service.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/plugin_registration_messages.proto")
dcp_add_protocol_library(dcp_protocol_plugin_registration_service SOURCES ${DCP_plugin_registration_service_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_plugin_registration_messages)

dcp_compile_proto(task_execution "${CMAKE_CURRENT_SOURCE_DIR}/task_execution.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types.proto")
dcp_add_protocol_library(dcp_protocol_task_execution SOURCES ${DCP_task_execution_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types)

dcp_compile_proto(task_lifecycle "${CMAKE_CURRENT_SOURCE_DIR}/task_lifecycle.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types.proto")
dcp_add_protocol_library(dcp_protocol_task_lifecycle SOURCES ${DCP_task_lifecycle_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types)

dcp_compile_proto(workflow "${CMAKE_CURRENT_SOURCE_DIR}/workflow.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/execution_types.proto")
dcp_add_protocol_library(dcp_protocol_workflow SOURCES ${DCP_workflow_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_execution_types)
