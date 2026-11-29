# 插件 SDK 只安装现有公共入口与真实链接闭包，不建立另一套运行时。
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(DCP_PLUGIN_SDK_AUTHOR_TARGETS
    dcp_warnings
    dcp_config
    dcp_log
    dcp_execution_contract
    dcp_plugin_api
    dcp_plugin_identity_resolver
    dcp_plugin_json_input
    dcp_plugin_input_snapshot
    dcp_plugin_application
)
set(DCP_PLUGIN_SDK_LINK_TARGETS
    dcp_process_identity
    dcp_net
    dcp_identity
    dcp_file
    dcp_crypto
    dcp_storage
    dcp_payload
    dcp_managed_process
    dcp_task_runtime
    dcp_task_stream
    dcp_execution_codec
    dcp_execution_client
    dcp_plugin_runtime
    dcp_plugin_registration
    dcp_plugin_registration_rpc
    dcp_plugin_rpc
    dcp_protocol_execution_types
    dcp_protocol_plugin_registration_messages
    dcp_protocol_plugin_registration_service
    dcp_protocol_task_execution
    dcp_protocol_task_lifecycle
    dcp_protocol_workflow
)
foreach(target IN LISTS DCP_PLUGIN_SDK_AUTHOR_TARGETS DCP_PLUGIN_SDK_LINK_TARGETS)
    string(REGEX REPLACE "^dcp_" "" export_name "${target}")
    if(NOT TARGET dcp::${export_name})
        add_library(dcp::${export_name} ALIAS ${target})
    endif()
    if(target IN_LIST DCP_PLUGIN_SDK_LINK_TARGETS)
        string(PREPEND export_name "_sdk_")
    endif()
    set_target_properties(${target} PROPERTIES EXPORT_NAME "${export_name}")
endforeach()
install(TARGETS ${DCP_PLUGIN_SDK_AUTHOR_TARGETS} ${DCP_PLUGIN_SDK_LINK_TARGETS} EXPORT DcpPluginSdkTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT plugin_sdk)
install(EXPORT DcpPluginSdkTargets NAMESPACE dcp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/DcpPluginSdk COMPONENT plugin_sdk)
set(DCP_PLUGIN_SDK_HEADERS
    contracts/ExecutionCall.h
    contracts/ExecutionOutcome.h
    contracts/PluginContract.h
    contracts/PluginVersion.h
    contracts/PluginRegistration.h
    infra/config/RuntimeCompatibility.h
    infra/config/YamlReader.h
    infra/log/Log.h
    plugins/framework/api/ExecutorOutcome.h
    plugins/framework/api/Plugin.h
    plugins/framework/api/PluginExecutionConfig.h
    plugins/framework/api/PluginExecutionContext.h
    plugins/framework/api/PluginExecutionRequest.h
    plugins/framework/application/PluginIdentityResolver.h
    plugins/framework/application/PluginProcessMain.h
    plugins/framework/input/InputSnapshotWriter.h
    plugins/framework/input/JsonInput.h
)
foreach(header IN LISTS DCP_PLUGIN_SDK_HEADERS)
    get_filename_component(directory "${header}" DIRECTORY)
    install(FILES "${PROJECT_SOURCE_DIR}/src/${header}"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/${directory}" COMPONENT plugin_sdk)
endforeach()
configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/cmake/DcpPluginSdkConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/plugin-sdk-cmake/DcpPluginSdkConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DcpPluginSdk")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/plugin-sdk-cmake/DcpPluginSdkConfigVersion.cmake"
    VERSION "${DCP_VERSION}" COMPATIBILITY SameMajorVersion)
install(FILES "${PROJECT_BINARY_DIR}/plugin-sdk-cmake/DcpPluginSdkConfig.cmake"
    "${PROJECT_BINARY_DIR}/plugin-sdk-cmake/DcpPluginSdkConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DcpPluginSdk" COMPONENT plugin_sdk)

# 公共依赖与已安装静态库必须使用相同版本/选项；插件只声明自己的额外依赖。
install(PROGRAMS prepare.py DESTINATION share/dcp/sdk COMPONENT plugin_sdk)
install(FILES conan/dependencies.py DESTINATION share/dcp/sdk/conan COMPONENT plugin_sdk)
install(FILES README.md DESTINATION share/dcp/sdk COMPONENT plugin_sdk)
