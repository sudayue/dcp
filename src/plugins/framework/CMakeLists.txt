# 作者接口、执行、登记、静态身份与进程装配分别编译。
find_package(Threads REQUIRED)
add_library(dcp_plugin_api STATIC api/Plugin.cpp api/PluginExecutionContext.cpp api/PluginExecutionRequest.cpp)
target_compile_features(dcp_plugin_api PUBLIC cxx_std_20)
target_include_directories(dcp_plugin_api PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/plugins/framework/internal/include>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_plugin_api PRIVATE dcp_execution_contract dcp::warnings)

add_library(dcp_plugin_log STATIC api/PluginLog.cpp)
target_compile_features(dcp_plugin_log PUBLIC cxx_std_20)
target_include_directories(dcp_plugin_log PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/plugins/framework/internal/include>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_plugin_log PRIVATE dcp::log dcp::warnings)
# spdlog 通过共享库间接加载 fmt。CMake 3.16 只跨静态库的私有依赖传递链接项。
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(dcp_plugin_log INTERFACE "-Wl,--disable-new-dtags")
endif()

add_library(dcp_plugin_identity_resolver STATIC application/PluginIdentityResolver.cpp)
target_link_libraries(dcp_plugin_identity_resolver PUBLIC dcp_execution_contract PRIVATE SQLite::SQLite3 dcp::warnings)

add_library(dcp_plugin_runtime STATIC
    execution/PluginRuntime.cpp
    execution/PluginInstanceConfiguration.cpp
    execution/ExecutionRuntime.cpp
    execution/ChildCallSession.cpp
    execution/ExecutionTracker.cpp
    execution/ExecutorResultPolicy.cpp
    execution/RuntimeActivity.cpp
    execution/RuntimeAdmission.cpp
    execution/RuntimeDrain.cpp
)
target_link_libraries(dcp_plugin_runtime
    PUBLIC
        dcp_plugin_api
        dcp_task_runtime
    PRIVATE
        dcp::log
        dcp::brpc
        dcp::identity
        Threads::Threads
        dcp::warnings
)

# 可选输入解析与后台快照分别链接，不扩散到核心执行机制。
add_library(dcp_plugin_json_input STATIC input/JsonInput.cpp)
target_link_libraries(dcp_plugin_json_input
    PUBLIC dcp_plugin_api nlohmann_json::nlohmann_json
    PRIVATE dcp::warnings)

add_library(dcp_plugin_input_snapshot STATIC input/InputSnapshotWriter.cpp)
target_include_directories(dcp_plugin_input_snapshot PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/plugins/framework/internal/include>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_plugin_input_snapshot
    PUBLIC nlohmann_json::nlohmann_json
    PRIVATE dcp_execution_contract dcp::crypto dcp::log Threads::Threads dcp::warnings)

add_library(dcp_plugin_registration STATIC registration/RegistrationSession.cpp)
target_link_libraries(dcp_plugin_registration PUBLIC dcp_execution_contract PRIVATE dcp::log dcp::warnings)

add_library(dcp_plugin_registration_rpc STATIC registration/PluginRegistrationClient.cpp)
target_link_libraries(dcp_plugin_registration_rpc
    PUBLIC
        dcp_execution_contract
    PRIVATE
        dcp_execution_codec
        dcp_protocol_plugin_registration_service
        dcp::brpc
        dcp::identity
        dcp::net
        dcp::log
        dcp::warnings
)

add_library(dcp_plugin_rpc STATIC
    delivery/PluginRuntimeRpc.cpp
    delivery/PluginTaskRpcBinding.cpp
    delivery/PluginTaskDelivery.cpp
)
target_link_libraries(dcp_plugin_rpc
    PUBLIC
        dcp_plugin_runtime
        dcp_protocol_task_lifecycle
        dcp_protocol_task_execution
        dcp_protocol_workflow
        dcp_execution_codec
        dcp_task_stream
    PRIVATE
        dcp::brpc
        dcp::identity
        dcp::net
        dcp::log
        dcp::warnings
)

add_library(dcp_plugin_application STATIC
    application/PluginHostApp.cpp
    application/PluginHostGeneration.cpp
    application/PluginInstanceSetup.cpp
    application/PluginTaskEndpoint.cpp
    application/PluginProcessMain.cpp
    application/PluginProcessOptions.cpp
)
target_link_libraries(dcp_plugin_application
    PUBLIC
        dcp_plugin_api
        nlohmann_json::nlohmann_json
    PRIVATE
        dcp_plugin_runtime
        dcp_plugin_rpc
        dcp_plugin_registration
        dcp_plugin_registration_rpc
        dcp_plugin_identity_resolver
        dcp_execution_client
        dcp::brpc
        dcp::config
        dcp::identity
        dcp::net
        dcp::log
        dcp::process_identity
        dcp::managed_process
        dcp::warnings
)

# brpc 的传递共享库需要 DT_RPATH；仓外消费者也遵守同一加载合同。
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_directories(dcp_plugin_application INTERFACE
        "$<TARGET_PROPERTY:brpc::brpc,INTERFACE_LINK_DIRECTORIES>")
    target_link_options(dcp_plugin_application INTERFACE
        "LINKER:--disable-new-dtags" "LINKER:--push-state,--no-as-needed,-lbrpc,--pop-state")
endif()

add_library(dcp_plugin_abi_runtime STATIC application/AbiPlugin.cpp application/PluginAbiLibrary.cpp)
target_link_libraries(dcp_plugin_abi_runtime PRIVATE
    dcp_plugin_abi dcp_plugin_api dcp_plugin_input_snapshot dcp_plugin_log dcp_payload
    nlohmann_json::nlohmann_json dcp::warnings ${CMAKE_DL_LIBS})

add_executable(dcp_plugin_host application/PluginAbiHostMain.cpp application/PluginPackage.cpp)
target_compile_definitions(dcp_plugin_host PRIVATE DCP_ABI_MACHINE="${DCP_TARGET_ARCH}")
target_link_libraries(dcp_plugin_host PRIVATE
    dcp_plugin_abi dcp_plugin_abi_runtime dcp_plugin_application dcp::config gflags::gflags
    dcp::warnings)
set_target_properties(dcp_plugin_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# 供宿主和仓内测试使用。
foreach(name IN ITEMS plugin_api plugin_log plugin_json_input plugin_input_snapshot plugin_application)
    add_library(dcp::${name} ALIAS dcp_${name})
endforeach()
