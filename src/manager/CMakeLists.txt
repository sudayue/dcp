# manager depends on protobuf-generated HTTP service stubs.
find_package(Protobuf REQUIRED)

# ManagerHttp.proto imports scheduler.proto via "common/proto/scheduler.proto".
# PROTOBUF_IMPORT_DIRS is set in parent CMakeLists to dcp/src/.
set(DCP_MANAGER_HTTP_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/ManagerHttp.proto")
protobuf_generate_cpp(DCP_MANAGER_HTTP_PROTO_SRCS DCP_MANAGER_HTTP_PROTO_HDRS
    ${DCP_MANAGER_HTTP_PROTO}
)

add_library(dcp_manager_core STATIC
    ManagerApp.cpp
    ManagerHttpServiceImpl.cpp
    ManagerService.cpp
    SchedulerServiceImpl.cpp
    store/ManagerStore.cpp
    store/WorkerStore.cpp
    store/ShardPolicy.cpp
    core/LeaseManager.cpp
    core/RetryPolicy.cpp
    core/WorkerRegistry.cpp
    core/TaskDispatcher.cpp
    ${DCP_MANAGER_HTTP_PROTO_SRCS}
)

target_include_directories(dcp_manager_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${PROJECT_SOURCE_DIR}/src/common
)

target_include_directories(dcp_manager_core
    SYSTEM
    PUBLIC
        ${DCP_THIRD_PARTY_INCLUDE}
        ${Protobuf_INCLUDE_DIRS}
)

target_link_libraries(dcp_manager_core PUBLIC dcp_common ${DCP_BRPC_LIB} ${Protobuf_LIBRARIES})

add_executable(dcp_manager
    ManagerMain.cpp
)

target_include_directories(dcp_manager
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_manager PRIVATE dcp_manager_core)
