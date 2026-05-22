# MasterHttp.proto 已移至 common/proto/，由 dcp_common 统一编译。
# MasterServiceImpl 通过 dcp_common 的 PUBLIC include 路径访问 MasterHttp.pb.h。

add_library(dcp_master_core STATIC
    MasterApp.cpp
    ResultCleanup.cpp
    Metrics.cpp
    service/MasterServiceImpl.cpp
    service/JobDispatcher.cpp
    service/ResultPersister.cpp
    service/FileWorkerRegistry.cpp
    service/DispatchChannelManager.cpp
    runtime/JobRuntime.cpp
)

target_include_directories(dcp_master_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(dcp_master_core PUBLIC dcp_common dcp::gflags)

add_executable(dcp_master
    MasterMain.cpp
)

target_include_directories(dcp_master
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_master PRIVATE dcp_master_core dcp::gflags)
