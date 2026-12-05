# 公共业务值合同，不依赖存储、通信和运行生命周期。
add_library(dcp_execution_contract STATIC ExecutionOutcome.cpp PluginContract.cpp PluginRegistration.cpp PluginVersion.cpp)
add_library(dcp::execution_contract ALIAS dcp_execution_contract)
target_include_directories(dcp_execution_contract PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>"
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/plugins/framework/internal/include>"
    "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_execution_contract PRIVATE dcp::identity dcp::warnings)

add_subdirectory(protocol)
