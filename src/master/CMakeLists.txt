# master depends on protobuf-generated HTTP service stubs.
# Protobuf is provided by dcp_common, no need to find_package again.

# MasterHttp.proto imports scheduler.proto via "common/proto/scheduler.proto".
# PROTOBUF_IMPORT_DIRS is set in parent CMakeLists to dcp/src/.
set(DCP_MASTER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/MasterHttp.proto")
set(DCP_MASTER_HTTP_PROTO_SRCS "${CMAKE_CURRENT_BINARY_DIR}/proto/MasterHttp.pb.cc")
set(DCP_MASTER_HTTP_PROTO_HDRS "${CMAKE_CURRENT_BINARY_DIR}/proto/MasterHttp.pb.h")
add_custom_command(
    OUTPUT "${DCP_MASTER_HTTP_PROTO_SRCS}" "${DCP_MASTER_HTTP_PROTO_HDRS}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/proto"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS} --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" -I"${CMAKE_CURRENT_SOURCE_DIR}" -I"${CMAKE_SOURCE_DIR}/src/common" -I"${CMAKE_SOURCE_DIR}/src" "${DCP_MASTER_HTTP_PROTO}"
    DEPENDS "${DCP_MASTER_HTTP_PROTO}"
    COMMENT "Generating MasterHttp.pb from MasterHttp.proto"
)

add_library(dcp_master_core STATIC
    MasterApp.cpp
    service/MasterServiceImpl.cpp
    runtime/JobRuntime.cpp
    ${DCP_MASTER_HTTP_PROTO_SRCS}
)

target_include_directories(dcp_master_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/proto
        ${PROJECT_SOURCE_DIR}/src/common
        ${CMAKE_BINARY_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main
)

target_link_libraries(dcp_master_core PUBLIC dcp_common dcp::gflags dcp::nlohmann_json)

add_executable(dcp_master
    MasterMain.cpp
)

target_include_directories(dcp_master
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_master PRIVATE dcp_master_core dcp::gflags)
