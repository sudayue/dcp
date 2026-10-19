# 作者接口、执行、登记、静态身份与进程装配分别编译。
find_package(Threads REQUIRED)
add_library(dcp_plugin_api STATIC execution/WorkflowContext.cpp)
target_include_directories(dcp_plugin_api PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_plugin_api PUBLIC dcp_execution_contract PRIVATE dcp::warnings)

add_library(dcp_plugin_identity_resolver STATIC application/PluginIdentityResolver.cpp)
target_link_libraries(dcp_plugin_identity_resolver PUBLIC dcp_execution_contract PRIVATE SQLite::SQLite3 dcp::warnings)

add_library(dcp_plugin_runtime STATIC
    execution/PluginRuntime.cpp
    execution/ComputeRuntime.cpp
    execution/WorkflowRuntime.cpp
    execution/ExecutionTracker.cpp
    execution/ExecutorResultPolicy.cpp
    execution/RuntimeActivity.cpp
    execution/RuntimeAdmission.cpp
    execution/RuntimeDrain.cpp
    execution/JsonInput.cpp
    execution/InputSnapshotWriter.cpp
)
target_link_libraries(dcp_plugin_runtime
    PUBLIC
        dcp_plugin_api
        dcp_task_runtime
        nlohmann_json::nlohmann_json
    PRIVATE
        dcp::log
        dcp::brpc
        dcp::identity
        dcp::crypto
        Threads::Threads
        dcp::warnings
)

add_library(dcp_plugin_registration STATIC registration/RegistrationSession.cpp)
target_link_libraries(dcp_plugin_registration PUBLIC dcp_execution_contract PRIVATE dcp::log dcp::warnings)

add_library(dcp_plugin_registration_rpc STATIC registration/PluginRegistrationClient.cpp)
target_link_libraries(dcp_plugin_registration_rpc
    PUBLIC
        dcp_execution_contract
    PRIVATE
        dcp_execution_codec
        dcp_protocol_plugin_registration_service
        dcp::brpc
        dcp::net
        dcp::log
        dcp::warnings
)

add_library(dcp_plugin_rpc STATIC
    execution/PluginRuntimeRpc.cpp
    execution/PluginTaskRpcBinding.cpp
    execution/PluginTaskDelivery.cpp
)
target_link_libraries(dcp_plugin_rpc
    PUBLIC
        dcp_plugin_runtime
        dcp_protocol_task_lifecycle
        dcp_protocol_task_execution
        dcp_protocol_workflow
        dcp_execution_codec
        dcp_task_stream
    PRIVATE
        dcp::brpc
        dcp::identity
        dcp::net
        dcp::log
        dcp::warnings
)

add_library(dcp_plugin_application STATIC
    application/PluginHostApp.cpp
    application/PluginHostGeneration.cpp
    application/PluginProcessMain.cpp
    application/PluginProcessOptions.cpp
)
target_link_libraries(dcp_plugin_application
    PUBLIC
        dcp_plugin_runtime
    PRIVATE
        dcp_plugin_rpc
        dcp_plugin_registration
        dcp_plugin_registration_rpc
        dcp_plugin_identity_resolver
        dcp_execution_client
        dcp::brpc
        dcp::config
        dcp::identity
        dcp::net
        dcp::log
        dcp::startup_readiness
        nlohmann_json::nlohmann_json
        dcp::warnings
)
