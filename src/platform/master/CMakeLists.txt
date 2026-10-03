# 业务状态、运行时、通信及应用装配分别归属唯一生产目标。
link_libraries(dcp::warnings)

add_library(dcp_master_core STATIC Job/JobTable.cpp Worker/WorkerDirectory.cpp)
target_include_directories(dcp_master_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_core PUBLIC dcp::execution_contract)

add_library(dcp_master_runtime STATIC
    Job/JobService.cpp Job/JobExecutor.cpp Job/JobRegistry.cpp Job/JobResultStore.cpp
    Runtime/RuntimeDb.cpp Worker/WorkerService.cpp Worker/WorkerReservation.cpp Worker/WorkerRegistration.cpp)
target_include_directories(dcp_master_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_runtime
    PUBLIC dcp_master_core
    PRIVATE dcp::brpc dcp::log dcp::identity SQLite::SQLite3 nlohmann_json::nlohmann_json)

add_library(dcp_master_rpc STATIC
    Worker/WorkerClient.cpp Worker/WorkerProbeClient.cpp Worker/MasterControlRpc.cpp
    Http/HttpGateway.cpp Http/HttpServer.cpp)
target_include_directories(dcp_master_rpc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_rpc
    PUBLIC dcp_master_core dcp_protocol_master_v3
    PRIVATE dcp_master_runtime dcp_protocol_worker_v3 dcp::execution_rpc_codec dcp::identity dcp::brpc dcp::httplib dcp::log dcp::net
            nlohmann_json::nlohmann_json)

add_library(dcp_master_app STATIC App/MasterApp.cpp App/MasterConfig.cpp)
target_include_directories(dcp_master_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_app
    PUBLIC dcp_master_core
    PRIVATE dcp_master_runtime dcp_master_rpc dcp::brpc dcp::config dcp::log dcp::net)

add_executable(dcp_master MasterMain.cpp)
target_link_libraries(dcp_master PRIVATE dcp_master_app dcp::brpc dcp::config dcp::log)
