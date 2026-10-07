# 统一组合根只依赖正式组件，不链接旧 MasterApp/WorkerApp/StandaloneApp。
link_libraries(dcp::warnings)
add_library(dcp_platform_core STATIC Task/TaskTree.cpp)
target_include_directories(dcp_platform_core PUBLIC ${PROJECT_SOURCE_DIR}/src/platform)
target_link_libraries(dcp_platform_core PUBLIC dcp::execution_contract)
add_library(dcp_platform_app STATIC App/PlatformApp.cpp)
target_include_directories(dcp_platform_app PUBLIC
    ${PROJECT_SOURCE_DIR}/src/platform
    ${PROJECT_SOURCE_DIR}/src/platform/master
    ${PROJECT_SOURCE_DIR}/src/platform/worker)
target_link_libraries(dcp_platform_app
    PUBLIC dcp_master_core dcp_worker_core
    PRIVATE dcp_master_runtime dcp_master_rpc dcp_worker_runtime dcp_worker_rpc
        dcp::brpc dcp::config dcp::identity dcp::net dcp::log)
add_executable(dcp_platform PlatformMain.cpp)
target_link_libraries(dcp_platform PRIVATE dcp_platform_app dcp::config)
