find_package(Threads REQUIRED)

dcp_compile_proto(http_gateway "${CMAKE_CURRENT_SOURCE_DIR}/api/protocol/http_gateway.proto")
dcp_add_protocol_library(dcp_protocol_platform_http SOURCES ${DCP_http_gateway_PROTO_SRCS})

dcp_compile_proto(node_control_v12 "${CMAKE_CURRENT_SOURCE_DIR}/node/protocol/node_control_v12.proto"
    IMPORT_DIRS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol"
    DEPENDS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/plugin_registration_messages.proto"
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/execution_types.proto"
)
dcp_add_protocol_library(dcp_protocol_node_control_v12 SOURCES ${DCP_node_control_v12_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_plugin_registration_messages dcp_protocol_execution_types)

dcp_compile_proto(node_execution_v12 "${CMAKE_CURRENT_SOURCE_DIR}/execution/protocol/node_execution_v12.proto"
    IMPORT_DIRS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol"
    DEPENDS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/task_execution.proto"
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/execution_types.proto"
)
dcp_add_protocol_library(dcp_protocol_node_execution_v12 SOURCES ${DCP_node_execution_v12_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_task_execution dcp_protocol_execution_types)

dcp_compile_proto(task_control_v12 "${CMAKE_CURRENT_SOURCE_DIR}/task/protocol/task_control_v12.proto"
    IMPORT_DIRS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol"
    DEPENDS
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/task_execution.proto"
        "${PROJECT_SOURCE_DIR}/src/contracts/protocol/execution_types.proto"
)
dcp_add_protocol_library(dcp_protocol_task_control_v12 SOURCES ${DCP_task_control_v12_PROTO_SRCS}
    DEPENDENCIES dcp_protocol_task_execution dcp_protocol_execution_types)

# 按业务组织源文件，以目标职责隔离值规则、同步状态、协议和装配。
function(dcp_platform_library name)
    add_library(${name} STATIC ${ARGN})
    target_include_directories(${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${name} PRIVATE dcp::warnings)
endfunction()
dcp_platform_library(dcp_platform_job_values job/JobTable.cpp)
target_link_libraries(dcp_platform_job_values PUBLIC dcp_execution_contract dcp_platform_node_values)
dcp_platform_library(dcp_platform_task_values task/TaskTree.cpp)
target_link_libraries(dcp_platform_task_values PUBLIC dcp_execution_contract dcp_platform_node_values)
dcp_platform_library(dcp_platform_node_values node/NodeDirectory.cpp)
target_link_libraries(dcp_platform_node_values PUBLIC dcp_execution_contract)
dcp_platform_library(dcp_platform_execution_values execution/PluginCatalog.cpp execution/ExecutionAdmission.cpp)
target_link_libraries(dcp_platform_execution_values PUBLIC dcp_execution_contract)

dcp_platform_library(dcp_platform_projection projection/RuntimeDb.cpp projection/NodeProjection.cpp)
target_link_libraries(dcp_platform_projection
    PUBLIC
        dcp_platform_node_values
    PRIVATE
        dcp::file
        SQLite::SQLite3
        dcp::log
        dcp::identity
        dcp::brpc
        nlohmann_json::nlohmann_json
)
dcp_platform_library(dcp_platform_node
    node/NodeService.cpp
    node/NodeRegistration.cpp
    node/NodeReservation.cpp
)
target_link_libraries(dcp_platform_node PUBLIC dcp_platform_node_values dcp::brpc PRIVATE dcp::log dcp::identity)
dcp_platform_library(dcp_platform_node_session node/NodeSession.cpp)
target_link_libraries(dcp_platform_node_session PUBLIC dcp_platform_node_values PRIVATE dcp::log dcp::identity Threads::Threads)
dcp_platform_library(dcp_platform_job
    job/JobService.cpp
    job/JobExecutor.cpp
    job/JobRegistry.cpp
)
target_link_libraries(dcp_platform_job
    PUBLIC
        dcp_platform_job_values
        dcp_platform_task
        dcp_platform_node
        dcp_payload
        dcp_task_runtime
        dcp::brpc
    PRIVATE
        dcp::log
        dcp::identity
)
dcp_platform_library(dcp_platform_task task/TaskCoordinator.cpp)
target_link_libraries(dcp_platform_task
    PUBLIC dcp_platform_task_values dcp_platform_node dcp_payload dcp_task_runtime dcp::brpc
    PRIVATE dcp::log dcp::identity
)
dcp_platform_library(dcp_platform_execution
    execution/NodeExecutionService.cpp
    execution/PluginDirectory.cpp
    execution/PluginService.cpp
)
target_link_libraries(dcp_platform_execution
    PUBLIC
        dcp_platform_execution_values
        dcp_task_runtime
        dcp::brpc
    PRIVATE
        dcp::log
        dcp::identity
        nlohmann_json::nlohmann_json
)

# Platform 内部的跨域 RPC 支持；不链接任何平台状态服务。
dcp_platform_library(dcp_platform_execution_rpc_support
    execution/ExecutionControlClient.cpp
    execution/ExecutionTransportFailure.cpp
)
target_link_libraries(dcp_platform_execution_rpc_support
    PUBLIC
        dcp_execution_contract
    PRIVATE
        dcp_execution_codec
        dcp_protocol_node_execution_v12
        dcp_protocol_task_lifecycle
        dcp::brpc
        dcp::net
        dcp::log
        dcp::warnings
)
dcp_platform_library(dcp_platform_task_rpc_support task/TaskInvocationRpcSupport.cpp)
target_link_libraries(dcp_platform_task_rpc_support
    PUBLIC
        dcp_execution_contract
        dcp_protocol_task_execution
    PRIVATE
        dcp_execution_codec
        dcp::brpc
        dcp::log
        dcp::warnings
)

dcp_platform_library(dcp_platform_node_transport
    node/NodeControlRpc.cpp
    node/NodeProbeClient.cpp
)
target_link_libraries(dcp_platform_node_transport
    PUBLIC
        dcp_platform_node
        dcp_protocol_node_control_v12
        dcp_protocol_node_execution_v12
    PRIVATE
        dcp_execution_codec
        dcp::brpc
        dcp::net
        dcp::log
        dcp::identity
)
dcp_platform_library(dcp_platform_node_client node/NodeControlClient.cpp)
target_link_libraries(dcp_platform_node_client
    PUBLIC dcp_platform_node_values
    PRIVATE dcp_protocol_node_control_v12 dcp_execution_codec dcp::brpc dcp::net dcp::log dcp::identity
)
dcp_platform_library(dcp_platform_task_rpc_binding task/TaskControlRpcBinding.cpp)
target_link_libraries(dcp_platform_task_rpc_binding
    PUBLIC dcp_execution_client
    PRIVATE dcp_protocol_task_control_v12 dcp_protocol_workflow dcp_protocol_task_lifecycle dcp::brpc
)
dcp_platform_library(dcp_platform_task_transport task/NodeExecutionClient.cpp task/TaskControlRpc.cpp task/TaskPublication.cpp)
target_link_libraries(dcp_platform_task_transport
    PUBLIC
        dcp_platform_task
        dcp_protocol_node_execution_v12
        dcp_protocol_task_execution
        dcp_protocol_task_control_v12
        dcp_protocol_workflow
        dcp_protocol_task_lifecycle
        dcp_execution_client
        dcp_platform_task_rpc_support
        dcp_platform_execution_rpc_support
        dcp_task_stream
    PRIVATE
        dcp_execution_codec
        dcp::brpc
        dcp::net
        dcp::log
        dcp::identity
)
dcp_platform_library(dcp_platform_execution_transport
    execution/NodeExecutionRpc.cpp
    execution/ExecutionPublication.cpp
    execution/PluginInvocationRpc.cpp
    execution/PluginRegistrationRpc.cpp
)
target_link_libraries(dcp_platform_execution_transport
    PUBLIC
        dcp_platform_execution
        dcp_protocol_node_execution_v12
        dcp_protocol_plugin_registration_service
        dcp_protocol_task_execution
        dcp_protocol_workflow
        dcp_protocol_task_lifecycle
        dcp_execution_client
        dcp_platform_task_rpc_support
        dcp_platform_execution_rpc_support
        dcp_task_stream
    PRIVATE
        dcp_execution_codec
        dcp_protocol_task_lifecycle
        dcp::brpc
        dcp::net
        dcp::log
        dcp::identity
)
dcp_platform_library(dcp_platform_api api/HttpServer.cpp api/HttpGateway.cpp api/HttpRoute.cpp)
target_link_libraries(dcp_platform_api
    PUBLIC
        dcp_platform_job
        dcp_platform_node
        dcp_platform_execution_values
    PRIVATE
        dcp_protocol_platform_http
        dcp::brpc
        dcp::net
        dcp::log
        nlohmann_json::nlohmann_json
)
dcp_platform_library(dcp_platform_role_rpc application/CombinedTaskRpc.cpp)
target_link_libraries(dcp_platform_role_rpc
    PUBLIC dcp_protocol_workflow dcp_protocol_task_lifecycle
    PRIVATE dcp::brpc dcp::log
)
dcp_platform_library(dcp_platform_application
    application/ControlRuntime.cpp
    application/ExecutionRuntime.cpp
    application/PlatformApp.cpp
    application/PlatformConfig.cpp
    application/PlatformConfigCommand.cpp
    application/PlatformGeneration.cpp
)
target_link_libraries(dcp_platform_application
    PUBLIC
        dcp_platform_job_values
        dcp_platform_node_values
    PRIVATE
        dcp_platform_role_rpc
        dcp_platform_job
        dcp_platform_node
        dcp_platform_execution
        dcp_platform_projection
        dcp_platform_node_transport
        dcp_platform_node_session
        dcp_platform_node_client
        dcp_platform_task
        dcp_platform_task_transport
        dcp_platform_task_rpc_binding
        dcp_platform_execution_transport
        dcp_platform_api
        dcp_execution_client
        dcp_platform_execution_rpc_support
        dcp::brpc
        dcp::config
        dcp::identity
        dcp::net
        dcp::log
        nlohmann_json::nlohmann_json
)
add_executable(dcp_platform application/PlatformMain.cpp)
target_link_libraries(dcp_platform
    PRIVATE
        dcp_platform_application
        dcp::config
        dcp::log
        dcp::brpc
        dcp::startup_readiness
        dcp::warnings
)
set_target_properties(dcp_platform PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
