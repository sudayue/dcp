# Worker 不链接 Master 实现、SQLite 或具体算法。
link_libraries(dcp::warnings)

add_library(dcp_worker_core STATIC Plugin/PluginCatalog.cpp Task/TaskAdmission.cpp)
target_include_directories(dcp_worker_core PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_core PUBLIC dcp::execution_contract)

add_library(dcp_worker_runtime STATIC
    Task/TaskService.cpp Plugin/PluginDirectory.cpp Plugin/PluginService.cpp Plugin/PluginRegistration.cpp)
target_include_directories(dcp_worker_runtime PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_runtime
    PUBLIC dcp_worker_core
    PRIVATE dcp::brpc dcp::log nlohmann_json::nlohmann_json)

add_library(dcp_worker_rpc STATIC
    Task/WorkerExecutionRpc.cpp Master/MasterSession.cpp
    Plugin/PluginClient.cpp Plugin/PluginRegistrationRpc.cpp)
target_include_directories(dcp_worker_rpc PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_rpc
    PUBLIC dcp_worker_core dcp_protocol_worker_v3
    PRIVATE dcp_worker_runtime dcp_protocol_master_v3 dcp_protocol_plugin_v3
            dcp::execution_rpc_codec
            dcp::brpc dcp::log dcp::identity dcp::net)

add_library(dcp_worker_app STATIC App/WorkerApp.cpp App/WorkerConfig.cpp)
target_include_directories(dcp_worker_app PUBLIC ${PROJECT_SOURCE_DIR}/src/platform ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_app
    PUBLIC dcp_worker_core
    PRIVATE dcp_worker_runtime dcp_worker_rpc dcp::brpc dcp::config dcp::log dcp::identity dcp::net)

add_executable(dcp_worker WorkerMain.cpp)
target_link_libraries(dcp_worker PRIVATE dcp_worker_app dcp::brpc dcp::config dcp::log)
