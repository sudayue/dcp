# 共用执行字段转换与拥有型任务通信；不依赖任何平台/插件专用实现。
add_library(dcp_task_runtime INTERFACE)
target_link_libraries(dcp_task_runtime INTERFACE dcp_payload dcp::warnings)

add_library(dcp_task_stream STATIC TaskStream.cpp TaskRelay.cpp)
target_link_libraries(dcp_task_stream
    PUBLIC
        dcp_task_runtime
    PRIVATE
        dcp_protocol_task_execution
        dcp_execution_codec
        dcp::brpc
        dcp::identity
        dcp::log
        dcp::warnings
)

add_library(dcp_execution_codec STATIC ExecutionCodec.cpp)
target_include_directories(dcp_execution_codec PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_execution_codec
    PUBLIC
        dcp_execution_contract
        dcp_protocol_execution_types
        dcp_protocol_plugin_registration_messages
        dcp_protocol_task_execution
        dcp_protocol_task_lifecycle
        dcp_protocol_workflow
    PRIVATE
        dcp::brpc
        dcp::net
        dcp::identity
        dcp::warnings
)

add_library(dcp_execution_client STATIC TaskInvocationClient.cpp)
target_link_libraries(dcp_execution_client
    PUBLIC
        dcp_execution_contract
        dcp_protocol_task_execution
        dcp_task_stream
    PRIVATE
        dcp_execution_codec
        dcp::brpc
        dcp::identity
        dcp::net
        dcp::log
        dcp::warnings
)
