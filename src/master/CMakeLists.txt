# 北向协议属于 Master，由独立目标生成，避免 Worker/common 依赖北向 HTTP API。
link_libraries(dcp::warnings)

set(DCP_MASTER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/Protocol/master_http.proto")
set(DCP_MASTER_HTTP_PROTO_SRC "${CMAKE_CURRENT_BINARY_DIR}/Protocol/master_http.pb.cc")
set(DCP_MASTER_HTTP_PROTO_HDR "${CMAKE_CURRENT_BINARY_DIR}/Protocol/master_http.pb.h")
set(DCP_COMMON_V2_PROTO "${PROJECT_SOURCE_DIR}/src/common/Protocol/Common/common_v2.proto")

add_custom_command(
    OUTPUT "${DCP_MASTER_HTTP_PROTO_SRC}" "${DCP_MASTER_HTTP_PROTO_HDR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Protocol"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
            --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
            -I"${CMAKE_CURRENT_SOURCE_DIR}"
            -I"${PROJECT_SOURCE_DIR}/src/common/Protocol/Common"
            "${DCP_MASTER_HTTP_PROTO}"
    DEPENDS "${DCP_MASTER_HTTP_PROTO}" "${DCP_COMMON_V2_PROTO}"
    COMMENT "Generating master_http.pb from master_http.proto"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties("${DCP_MASTER_HTTP_PROTO_SRC}" PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

add_library(dcp_master_http_protocol STATIC
    "${DCP_MASTER_HTTP_PROTO_SRC}"
    Protocol/MasterHttpProtocolAdapter.cpp
)
target_include_directories(dcp_master_http_protocol PUBLIC
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/Protocol"
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/src/common"
)
target_link_libraries(dcp_master_http_protocol PUBLIC dcp_protocol_common_v2 protobuf::libprotobuf dcp::plugin_identity)

add_dependencies(dcp_master_http_protocol dcp_protocol_common_v2)

add_library(dcp_master_core STATIC
    App/MasterApp.cpp
    App/MasterConfig.cpp
    Http/HttpGateway.cpp
    Job/JobService.cpp
    Job/JobExecutor.cpp
    Job/JobRegistry.cpp
    Runtime/RuntimeDb.cpp
    Worker/WorkerService.cpp
    Worker/WorkerTypes.cpp
    Worker/WorkerClient.cpp
    Worker/WorkerProbeClient.cpp
    Worker/WorkerReportRpc.cpp
    Worker/MasterControlV2Rpc.cpp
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
        dcp_protocol_master_v2
        dcp_protocol_worker_v2
        dcp_master_http_protocol
        SQLite::SQLite3
    PRIVATE
        dcp::log
        dcp::identity
        dcp::net
        dcp::plugin_identity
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
