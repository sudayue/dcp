# 北向协议属于 Master，由独立目标生成，避免 Worker/common 依赖北向 HTTP API。
set(DCP_MASTER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/Proto/MasterHttp.proto")
set(DCP_MASTER_HTTP_PROTO_SRC "${CMAKE_CURRENT_BINARY_DIR}/Proto/MasterHttp.pb.cc")
set(DCP_MASTER_HTTP_PROTO_HDR "${CMAKE_CURRENT_BINARY_DIR}/Proto/MasterHttp.pb.h")

add_custom_command(
    OUTPUT "${DCP_MASTER_HTTP_PROTO_SRC}" "${DCP_MASTER_HTTP_PROTO_HDR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Proto"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
            --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
            -I"${CMAKE_CURRENT_SOURCE_DIR}"
            "${DCP_MASTER_HTTP_PROTO}"
    DEPENDS "${DCP_MASTER_HTTP_PROTO}"
    COMMENT "Generating MasterHttp.pb from MasterHttp.proto"
)

add_library(dcp_master_http_protocol STATIC "${DCP_MASTER_HTTP_PROTO_SRC}")
target_include_directories(dcp_master_http_protocol PUBLIC
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/Proto"
)
target_link_libraries(dcp_master_http_protocol PUBLIC protobuf::libprotobuf)

add_library(dcp_master_core STATIC
    MasterApp.cpp
    MasterConfig.cpp
    Gateway/MasterHttpGateway.cpp
    Gateway/WorkerControlGateway.cpp
    Job/JobManager.cpp
    Job/RouteJobCoordinator.cpp
    Job/JobDispatcher.cpp
    Scheduler/WorkerDirectory.cpp
    Scheduler/WorkerChannelPool.cpp
    Scheduler/RemoteJobExecutor.cpp
    Job/JobRuntime.cpp
)

target_include_directories(dcp_master_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(dcp_master_core
    PUBLIC
        dcp::brpc
        dcp::config
        dcp::protocol
        dcp::protocol_validation
        dcp_master_http_protocol
    PRIVATE
        dcp::log
        dcp::plugin_sdk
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
        dcp_master_core
)
