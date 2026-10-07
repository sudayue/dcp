# 迁移期旧 App；正式组件已经归属唯一 Platform。消费者迁移后删除。
link_libraries(dcp::warnings)
add_library(dcp_worker_app STATIC App/WorkerApp.cpp App/WorkerConfig.cpp)
target_include_directories(dcp_worker_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_worker_app PUBLIC dcp_platform_core
    PRIVATE dcp_platform_runtime dcp_platform_rpc dcp::brpc dcp::config dcp::log dcp::net dcp::identity)
add_executable(dcp_worker WorkerMain.cpp)
target_link_libraries(dcp_worker PRIVATE dcp_worker_app dcp::brpc dcp::config dcp::log)
