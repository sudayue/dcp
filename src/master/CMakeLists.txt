# master depends on protobuf-generated HTTP service stubs.
find_package(Protobuf REQUIRED)

# MasterHttp.proto imports scheduler.proto via "common/proto/scheduler.proto".
# PROTOBUF_IMPORT_DIRS is set in parent CMakeLists to dcp/src/.
set(DCP_MASTER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/MasterHttp.proto")
protobuf_generate_cpp(DCP_MASTER_HTTP_PROTO_SRCS DCP_MASTER_HTTP_PROTO_HDRS
    ${DCP_MASTER_HTTP_PROTO}
)

add_library(dcp_master_core STATIC
    MasterApp.cpp
    service/MasterServiceImpl.cpp
    shard/GenericShardProcessor.cpp
    registry/AlgorithmRegistry.cpp
    runtime/JobRuntime.cpp
    ${DCP_MASTER_HTTP_PROTO_SRCS}
)

target_include_directories(dcp_master_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_master_core
    SYSTEM
    PUBLIC
        ${DCP_THIRD_PARTY_INCLUDE}
        ${Protobuf_INCLUDE_DIRS}
)

target_link_libraries(dcp_master_core PUBLIC dcp_common gflags ${DCP_BRPC_LIB} ${Protobuf_LIBRARIES} uuid)

add_executable(dcp_master
    MasterMain.cpp
)

target_include_directories(dcp_master
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_master PRIVATE dcp_master_core gflags)
