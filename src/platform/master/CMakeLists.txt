# 迁移期旧 App；正式组件已经归属唯一 Platform。消费者迁移后删除。
link_libraries(dcp::warnings)
add_library(dcp_master_app STATIC App/MasterApp.cpp App/MasterConfig.cpp)
target_include_directories(dcp_master_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_master_app PUBLIC dcp_platform_core
    PRIVATE dcp_platform_runtime dcp_platform_rpc dcp::brpc dcp::config dcp::log dcp::net)
add_executable(dcp_master MasterMain.cpp)
target_link_libraries(dcp_master PRIVATE dcp_master_app dcp::brpc dcp::config dcp::log)
