add_library(dcp_master_core STATIC Job/JobTable.cpp Worker/WorkerDirectory.cpp)
target_include_directories(dcp_master_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_core PUBLIC dcp::execution_contract PRIVATE dcp::warnings)

# 北向 HTTP 已切换为 cpp-httplib + nlohmann/json（R10），不再有 protoc 生成的北向协议目标。
link_libraries(dcp::warnings)

add_library(dcp_master_runtime STATIC
    App/MasterApp.cpp
    App/MasterConfig.cpp
    Http/HttpGateway.cpp
    Http/HttpServer.cpp
    Job/JobService.cpp
    Job/JobExecutor.cpp
    Job/JobRegistry.cpp
    Runtime/RuntimeDb.cpp
    Worker/WorkerService.cpp
    Worker/WorkerTypes.cpp
    Worker/WorkerClient.cpp
    Worker/WorkerProbeClient.cpp
    Worker/MasterControlV2Rpc.cpp
)

target_include_directories(dcp_master_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_master_runtime
    PUBLIC
        dcp_master_core
        dcp::brpc
        dcp::config
        dcp::execution_contract
        dcp::protocol_validation
        dcp_protocol_master_v2
        dcp_protocol_worker_v2
        SQLite::SQLite3
    PRIVATE
        dcp::httplib
        dcp::log
        dcp::identity
        dcp::net
        nlohmann_json::nlohmann_json
)

add_executable(dcp_master
    MasterMain.cpp
)

target_include_directories(dcp_master
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_master
    PRIVATE
        dcp::brpc
        dcp::config
        dcp::log
        dcp_master_runtime
)
