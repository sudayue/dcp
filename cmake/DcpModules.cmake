dcp_register_module(dcp_config infra.config utility
    SOURCES
        src/infra/config/YamlReader.cpp
        src/infra/config/RuntimeCompatibility.cpp
    HEADERS
        src/infra/config/YamlReader.h
        src/infra/config/RuntimeCompatibility.h
)

dcp_register_module(dcp_file infra.file utility
    HEADERS src/infra/file/UniqueFileDescriptor.h
)

dcp_register_module(dcp_process_identity infra.process utility
    SOURCES src/infra/process/ProcessIdentity.cpp
    HEADERS src/infra/process/ProcessIdentity.h
)

dcp_register_module(dcp_crypto infra.crypto utility
    SOURCES src/infra/crypto/Sha256.cpp
    HEADERS src/infra/crypto/Sha256.h
)

dcp_register_module(dcp_storage infra.storage state
    SOURCES src/infra/storage/FileStore.cpp
    HEADERS src/infra/storage/FileStore.h
)

dcp_register_module(dcp_payload infra.payload state
    SOURCES src/infra/payload/Payload.cpp
    HEADERS src/infra/payload/Payload.h
)

dcp_register_module(dcp_task_runtime transport state
    HEADERS
        src/transport/TaskExecution.h
)

dcp_register_module(dcp_task_stream transport transport
    SOURCES
        src/transport/TaskRelay.cpp
        src/transport/TaskStream.cpp
    HEADERS
        src/transport/RpcLimits.h
        src/transport/TaskStream.h
    PRIVATE_HEADERS
        src/transport/TaskStreamInternal.h
)

dcp_register_module(dcp_execution_client transport transport
    SOURCES
        src/transport/TaskInvocationClient.cpp
    HEADERS
        src/transport/TaskInvocationClient.h
        src/transport/TaskRpcBinding.h
)

dcp_register_module(dcp_execution_codec transport transport
    SOURCES
        src/transport/ExecutionCodec.cpp
    HEADERS
        src/transport/ExecutionCodec.h
)

dcp_register_module(dcp_execution_contract contracts values
    SOURCES
        src/contracts/ExecutionOutcome.cpp
        src/contracts/PluginContract.cpp
        src/contracts/PluginRegistration.cpp
        src/contracts/PluginVersion.cpp
    HEADERS
        src/plugins/framework/internal/include/dcp/plugin/Types.h
        src/plugins/framework/internal/include/dcp/plugin/Workflow.h
        src/contracts/ExecutionCall.h
        src/contracts/ExecutionOutcome.h
        src/contracts/ExecutionState.h
        src/contracts/PluginContract.h
        src/contracts/PluginRegistration.h
        src/contracts/PluginVersion.h
)

dcp_register_module(dcp_identity infra.identity utility
    SOURCES
        src/infra/identity/Uuid.cpp
    HEADERS
        src/infra/identity/Uuid.h
)

dcp_register_module(dcp_log infra.log utility
    SOURCES
        src/infra/log/LogConfig.cpp
    HEADERS
        src/infra/log/Log.h
        src/infra/log/LogConfig.h
)

dcp_register_module(dcp_net infra.net utility
    SOURCES
        src/infra/net/Endpoint.cpp
    HEADERS
        src/infra/net/Endpoint.h
)

# 仓内宿主共享的上下文端口由 SDK 安装清单控制对外交付。
dcp_register_module(dcp_plugin_api plugins.framework.api state
    SOURCES
        src/plugins/framework/api/Plugin.cpp
        src/plugins/framework/api/PluginExecutionRequest.cpp
        src/plugins/framework/api/PluginExecutionContext.cpp
    HEADERS
        src/plugins/framework/internal/include/dcp/plugin/Plugin.h
        src/plugins/framework/api/Plugin.h
        src/plugins/framework/api/PluginCaller.h
        src/plugins/framework/api/PluginExecutionConfig.h
        src/plugins/framework/api/PluginExecutionContext.h
        src/plugins/framework/api/ExecutorOutcome.h
        src/plugins/framework/api/PluginExecutionRequest.h
        src/plugins/framework/api/PluginContextPorts.h
)

dcp_register_module(dcp_plugin_log plugins.framework.api utility
    SOURCES
        src/plugins/framework/api/PluginLog.cpp
    HEADERS
        src/plugins/framework/api/PluginLog.h
)

dcp_register_module(dcp_plugin_application plugins.framework.application assembly
    SOURCES
        src/plugins/framework/application/PluginHostApp.cpp
        src/plugins/framework/application/PluginHostGeneration.cpp
        src/plugins/framework/application/PluginProcessMain.cpp
        src/plugins/framework/application/PluginProcessOptions.cpp
        src/plugins/framework/application/PluginInstanceSetup.cpp
        src/plugins/framework/application/PluginTaskEndpoint.cpp
    HEADERS
        src/plugins/framework/internal/include/dcp/plugin/Process.h
        src/plugins/framework/application/HostProcessExitGuard.h
        src/plugins/framework/application/PluginHostApp.h
        src/plugins/framework/application/PluginProcessOptions.h
        src/plugins/framework/application/PluginProcessMain.h
        src/plugins/framework/application/PluginInstanceSetup.h
    PRIVATE_HEADERS
        src/plugins/framework/application/PluginHostGeneration.h
        src/plugins/framework/application/PluginTaskEndpoint.h
)

dcp_register_module(dcp_plugin_abi_runtime plugins.framework.application assembly
    SOURCES
        src/plugins/framework/application/AbiPlugin.cpp
        src/plugins/framework/application/PluginAbiLibrary.cpp
    HEADERS
        src/plugins/framework/application/AbiPlugin.h
        src/plugins/framework/application/PluginAbiLibrary.h
)

dcp_register_module(dcp_plugin_host plugins.framework.application assembly
    SOURCES
        src/plugins/framework/application/PluginAbiHostMain.cpp
        src/plugins/framework/application/PluginPackage.cpp
    PRIVATE_HEADERS
        src/plugins/framework/application/PluginPackage.h
)
dcp_register_module(dcp_plugin_abi sdk.plugin utility
    HEADERS sdk/include/dcp/plugin/Abi.h
)

if(TARGET dcp_acoustic_abi)
    dcp_register_module(dcp_acoustic_abi plugins.acoustic assembly
        SOURCES plugins/acoustic/src/FastAcousticAbi.cpp
    )
endif()

dcp_register_module(dcp_plugin_identity_resolver plugins.framework.application domain
    SOURCES
        src/plugins/framework/application/PluginIdentityResolver.cpp
    HEADERS
        src/plugins/framework/application/PluginIdentityCatalog.h
        src/plugins/framework/application/PluginIdentityResolver.h
)

dcp_register_module(dcp_plugin_registration plugins.framework.registration state
    SOURCES
        src/plugins/framework/registration/RegistrationSession.cpp
    HEADERS
        src/plugins/framework/registration/RegistrationSession.h
)

dcp_register_module(dcp_plugin_registration_rpc plugins.framework.registration transport
    SOURCES
        src/plugins/framework/registration/PluginRegistrationClient.cpp
    HEADERS
        src/plugins/framework/registration/PluginRegistrationClient.h
)

dcp_register_module(dcp_plugin_rpc plugins.framework.delivery transport
    SOURCES
        src/plugins/framework/delivery/PluginRuntimeRpc.cpp
        src/plugins/framework/delivery/PluginTaskRpcBinding.cpp
        src/plugins/framework/delivery/PluginTaskDelivery.cpp
    HEADERS
        src/plugins/framework/delivery/PluginRuntimeRpc.h
        src/plugins/framework/delivery/PluginTaskDelivery.h
        src/plugins/framework/delivery/PluginTaskRpcBinding.h
)

dcp_register_module(dcp_plugin_runtime plugins.framework.execution state
    SOURCES
        src/plugins/framework/execution/ExecutionRuntime.cpp
        src/plugins/framework/execution/PluginInstanceConfiguration.cpp
        src/plugins/framework/execution/ExecutionTracker.cpp
        src/plugins/framework/execution/PluginRuntime.cpp
        src/plugins/framework/execution/RuntimeActivity.cpp
        src/plugins/framework/execution/RuntimeAdmission.cpp
        src/plugins/framework/execution/RuntimeDrain.cpp
        src/plugins/framework/execution/ChildCallSession.cpp
        src/plugins/framework/execution/ExecutorResultPolicy.cpp
    HEADERS
        src/plugins/framework/execution/ExecutionRuntime.h
        src/plugins/framework/execution/ExecutionTracker.h
        src/plugins/framework/execution/PluginRuntime.h
        src/plugins/framework/execution/HostedExecution.h
        src/plugins/framework/execution/PluginInstanceConfiguration.h
        src/plugins/framework/execution/RuntimeActivity.h
        src/plugins/framework/execution/RuntimeAdmission.h
        src/plugins/framework/execution/RuntimeDrain.h
        src/plugins/framework/execution/ChildCallSession.h
        src/plugins/framework/execution/PluginExecutionLimits.h
        src/plugins/framework/execution/PluginShutdown.h
    PRIVATE_HEADERS
        src/plugins/framework/execution/ExecutorResultPolicy.h
)

dcp_register_module(dcp_plugin_json_input plugins.framework.input domain
    SOURCES
        src/plugins/framework/input/JsonInput.cpp
    HEADERS
        src/plugins/framework/internal/include/dcp/plugin/Input.h
        src/plugins/framework/input/JsonInput.h
)

dcp_register_module(dcp_plugin_input_snapshot plugins.framework.input state
    SOURCES
        src/plugins/framework/input/InputSnapshotWriter.cpp
    HEADERS
        src/plugins/framework/input/InputSnapshotWriter.h
)

dcp_register_module(dcp_managed_process infra.process state
    SOURCES src/infra/process/ManagedProcess.cpp src/infra/process/ConsoleCapture.cpp
    HEADERS src/infra/process/ManagedProcess.h
    PRIVATE_HEADERS src/infra/process/ConsoleCapture.h
)

if(DCP_BUILD_PLATFORM)
dcp_register_module(dcp_platform platform.application assembly
    SOURCES
        src/platform/application/PlatformMain.cpp
)

dcp_register_module(dcp_platform_api platform.api transport
    SOURCES
        src/platform/api/HttpError.cpp
        src/platform/api/HttpGateway.cpp
        src/platform/api/HttpRoute.cpp
        src/platform/api/HttpServer.cpp
    HEADERS
        src/platform/api/HttpError.h
        src/platform/api/HttpGateway.h
        src/platform/api/HttpRoute.h
        src/platform/api/HttpServer.h
        src/platform/api/HttpServerOptions.h
        src/platform/api/HttpTypes.h
)

dcp_register_module(dcp_platform_role_rpc platform.application transport
    SOURCES src/platform/application/CombinedTaskRpc.cpp
    HEADERS src/platform/application/CombinedTaskRpc.h
)

dcp_register_module(dcp_platform_application platform.application assembly
    SOURCES
        src/platform/application/ControlRuntime.cpp
        src/platform/application/PlatformExecutionRuntime.cpp
        src/platform/application/PlatformApp.cpp
        src/platform/application/PlatformConfig.cpp
        src/platform/application/PlatformConfigCommand.cpp
        src/platform/application/PlatformGeneration.cpp
    HEADERS
        src/platform/application/PlatformApp.h
        src/platform/application/PlatformOptions.h
        src/platform/application/PlatformConfigCommand.h
    PRIVATE_HEADERS
        src/platform/application/ControlRuntime.h
        src/platform/application/PlatformExecutionRuntime.h
        src/platform/application/PlatformGeneration.h
        src/platform/application/ExecutionPorts.h
)

dcp_register_module(dcp_platform_execution platform.execution state
    SOURCES
        src/platform/execution/NodeExecutionService.cpp
        src/platform/execution/PluginDirectory.cpp
        src/platform/execution/PluginService.cpp
    HEADERS
        src/platform/execution/NodeExecutionService.h
        src/platform/execution/PluginDirectory.h
        src/platform/execution/PluginService.h
)

dcp_register_module(dcp_platform_execution_transport platform.execution transport
    SOURCES
        src/platform/execution/NodeExecutionRpc.cpp
        src/platform/execution/ExecutionPublication.cpp
        src/platform/execution/PluginInvocationRpc.cpp
        src/platform/execution/PluginRegistrationRpc.cpp
    HEADERS
        src/platform/execution/NodeExecutionRpc.h
        src/platform/execution/ExecutionPublication.h
        src/platform/execution/PluginInvocationRpc.h
        src/platform/execution/PluginRegistrationRpc.h
)

dcp_register_module(dcp_platform_execution_values platform.execution values
    SOURCES
        src/platform/execution/ExecutionAdmission.cpp
        src/platform/execution/PluginCatalog.cpp
    HEADERS
        src/platform/execution/ExecutionAdmission.h
        src/platform/execution/ExecutionTypes.h
        src/platform/execution/NodeExecutionOptions.h
        src/platform/execution/PluginCatalog.h
        src/platform/execution/PluginTypes.h
)

dcp_register_module(dcp_platform_job platform.job state
    SOURCES
        src/platform/job/JobExecutor.cpp
        src/platform/job/JobRegistry.cpp
        src/platform/job/JobResult.cpp
        src/platform/job/JobService.cpp
    HEADERS
        src/platform/job/JobExecutor.h
        src/platform/job/JobRegistry.h
        src/platform/job/JobResult.h
        src/platform/job/JobService.h
)

dcp_register_module(dcp_platform_job_values platform.job values
    SOURCES
        src/platform/job/JobTable.cpp
    HEADERS
        src/platform/job/JobOptions.h
        src/platform/job/JobTable.h
        src/platform/job/JobTypes.h
)

dcp_register_module(dcp_platform_node platform.node state
    SOURCES
        src/platform/node/NodeRegistration.cpp
        src/platform/node/NodeReservation.cpp
        src/platform/node/NodeService.cpp
    HEADERS
        src/platform/node/NodeRegistration.h
        src/platform/node/NodeReservation.h
        src/platform/node/NodeService.h
        src/platform/node/NodeOptions.h
    PRIVATE_HEADERS
        src/platform/node/NodeDirectoryOwner.h
)

dcp_register_module(dcp_platform_node_transport platform.node transport
    SOURCES
        src/platform/node/NodeControlRpc.cpp
        src/platform/node/NodeProbeClient.cpp
    HEADERS
        src/platform/node/NodeControlRpc.h
        src/platform/node/NodeProbeClient.h
)

dcp_register_module(dcp_platform_node_values platform.node values
    SOURCES
        src/platform/node/NodeDirectory.cpp
    HEADERS
        src/platform/node/NodeDirectory.h
        src/platform/node/NodeReportLimits.h
        src/platform/node/NodeTypes.h
)

dcp_register_module(dcp_platform_projection platform.projection state
    SOURCES
        src/platform/projection/NodeProjection.cpp
        src/platform/projection/RuntimeDb.cpp
    HEADERS
        src/platform/projection/NodeProjection.h
        src/platform/projection/RuntimeDb.h
        src/platform/projection/RuntimeDbOptions.h
)

dcp_register_module(dcp_platform_execution_rpc_support platform.execution transport
    SOURCES src/platform/execution/ExecutionControlClient.cpp src/platform/execution/ExecutionTransportFailure.cpp
    HEADERS src/platform/execution/ExecutionControlClient.h src/platform/execution/ExecutionTransportFailure.h
)

dcp_register_module(dcp_platform_task_values platform.task values
    SOURCES
        src/platform/task/TaskTree.cpp
    HEADERS
        src/platform/task/TaskCoordinatorOptions.h
        src/platform/task/TaskTree.h
        src/platform/task/TaskTypes.h
)

dcp_register_module(dcp_platform_task platform.task state
    SOURCES
        src/platform/task/TaskCoordinator.cpp
    HEADERS
        src/platform/task/TaskCoordinator.h
        src/platform/task/TaskExecutionPort.h
)

dcp_register_module(dcp_platform_task_transport platform.task transport
    SOURCES
        src/platform/task/NodeExecutionClient.cpp
        src/platform/task/TaskControlRpc.cpp
        src/platform/task/TaskPublication.cpp
    HEADERS
        src/platform/task/NodeExecutionClient.h
        src/platform/task/TaskControlRpc.h
        src/platform/task/TaskPublication.h
)

dcp_register_module(dcp_platform_task_rpc_binding platform.task transport
    SOURCES
        src/platform/task/TaskControlRpcBinding.cpp
    HEADERS
        src/platform/task/TaskControlRpcBinding.h
)

dcp_register_module(dcp_platform_node_session platform.node.session state
    SOURCES
        src/platform/node/NodeSession.cpp
    HEADERS
        src/platform/node/NodeSession.h
)

dcp_register_module(dcp_platform_node_client platform.node.session transport
    SOURCES
        src/platform/node/NodeControlClient.cpp
    HEADERS
        src/platform/node/NodeControlClient.h
        src/platform/node/NodeControlClientOptions.h
)

dcp_register_module(dcp_process_signal infra.process assembly
    SOURCES src/infra/process/ProcessSignalMain.cpp
)
endif()

foreach(plugin IN LISTS DCP_PLUGINS)
    include("${PROJECT_SOURCE_DIR}/plugins/${plugin}/cmake/Modules.cmake")
endforeach()
