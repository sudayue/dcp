# 平台只提供通用执行链，不包含声学和环境业务。
set(PROTOBUF_IMPORT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/common/Protocol")
add_subdirectory(common)
add_subdirectory(plugin)

# 唯一平台组件归属；控制与执行仅为同一程序内部能力。
link_libraries(dcp::warnings)
add_library(dcp_platform_core STATIC
    core/job/JobTable.cpp core/node/WorkerDirectory.cpp
    core/execution/PluginCatalog.cpp core/task/TaskAdmission.cpp core/task/TaskTree.cpp)
target_include_directories(dcp_platform_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_platform_core PUBLIC dcp::execution_contract)

add_library(dcp_platform_runtime STATIC
    runtime/job/JobService.cpp runtime/job/JobExecutor.cpp runtime/job/JobRegistry.cpp
    runtime/job/JobResultStore.cpp runtime/projection/RuntimeDb.cpp
    runtime/node/WorkerService.cpp runtime/node/WorkerReservation.cpp runtime/node/WorkerRegistration.cpp
    runtime/task/TaskService.cpp runtime/task/TaskCoordinator.cpp runtime/execution/PluginDirectory.cpp
    runtime/execution/PluginService.cpp runtime/execution/PluginRegistration.cpp)
target_link_libraries(dcp_platform_runtime PUBLIC dcp_platform_core dcp::brpc
    PRIVATE dcp::log dcp::identity SQLite::SQLite3 nlohmann_json::nlohmann_json)

add_library(dcp_platform_rpc STATIC
    rpc/node/WorkerClient.cpp rpc/node/WorkerProbeClient.cpp rpc/node/MasterControlRpc.cpp
    rpc/node/MasterSession.cpp rpc/http/HttpGateway.cpp rpc/http/HttpServer.cpp
    rpc/task/WorkerExecutionRpc.cpp rpc/task/TaskInvocationRpc.cpp rpc/plugin/PluginClient.cpp rpc/plugin/PluginRegistrationRpc.cpp)
target_link_libraries(dcp_platform_rpc PUBLIC dcp_platform_core dcp_protocol_node_v4 dcp_protocol_task_v4
    PRIVATE dcp_platform_runtime dcp_protocol_plugin_v4 dcp_execution_v4_codec dcp::identity dcp::brpc
        dcp::httplib dcp::log dcp::net nlohmann_json::nlohmann_json)

add_library(dcp_platform_app STATIC app/PlatformApp.cpp app/PlatformConfig.cpp)
target_link_libraries(dcp_platform_app PUBLIC dcp_platform_core
    PRIVATE dcp_platform_runtime dcp_platform_rpc dcp_task_client dcp_execution_control_client dcp::brpc dcp::config dcp::identity dcp::net dcp::log)
add_executable(dcp_platform app/PlatformMain.cpp)
target_link_libraries(dcp_platform PRIVATE dcp_platform_app dcp::config dcp::log dcp::brpc)
