# 明确生产文件职责；新增文件必须在所属目标声明，不按目录模板推断。
dcp_register_module(dcp_acoustic plugins.acoustic assembly
    SOURCES
        src/plugins/acoustic/AcousticMain.cpp
)
dcp_register_module(dcp_acoustic_codec modules.acoustic transport
    SOURCES
        src/modules/acoustic/codec/SectionCodec.cpp
    HEADERS
        src/modules/acoustic/codec/MessageLimits.h
        src/modules/acoustic/codec/SectionCodec.h
        src/modules/acoustic/codec/SectionWireFields.h
)
dcp_register_module(dcp_acoustic_contract modules.acoustic values
    SOURCES
        src/modules/acoustic/CalculationPlan.cpp
        src/modules/acoustic/Contract/ResultAssembler.cpp
        src/modules/acoustic/FieldComposition.cpp
        src/modules/acoustic/InputContract.cpp
)
dcp_register_module(dcp_acoustic_execution plugins.acoustic domain
    SOURCES
        src/plugins/acoustic/AcousticConfiguration.cpp
        src/plugins/acoustic/AcousticExecutor.cpp
        src/plugins/acoustic/AcousticWorkflow.cpp
    HEADERS
        src/plugins/acoustic/AcousticConfiguration.h
        src/plugins/acoustic/AcousticExecutor.h
        src/plugins/acoustic/AcousticWorkflow.h
)
dcp_register_module(dcp_acoustic_preparation modules.acoustic domain
    SOURCES
        src/modules/acoustic/Preparation/AcousticDataCatalog.cpp
        src/modules/acoustic/Preparation/AcousticEnvironmentPreparer.cpp
        src/modules/acoustic/Preparation/SoundSpeedAssimilation.cpp
    HEADERS
        src/modules/acoustic/Preparation/AcousticDataCatalog.h
        src/modules/acoustic/Preparation/AcousticEnvironmentPreparer.h
        src/modules/acoustic/Preparation/PreparationTypes.h
        src/modules/acoustic/Preparation/SoundSpeedAssimilation.h
)
dcp_register_module(dcp_acoustic_request_codec modules.acoustic transport
    SOURCES
        src/modules/acoustic/codec/CalculationJson.cpp
    HEADERS
        src/modules/acoustic/codec/CalculationJson.h
)
dcp_register_module(dcp_acoustic_result_codec modules.acoustic transport
    SOURCES
        src/modules/acoustic/codec/CalculationCodec.cpp
    HEADERS
        src/modules/acoustic/codec/CalculationCodec.h
)
dcp_register_module(dcp_acoustic_solver modules.acoustic domain
    SOURCES
        src/modules/acoustic/Internal/Engine/Attenuation.cpp
        src/modules/acoustic/Internal/Engine/Boundary.cpp
        src/modules/acoustic/Internal/Engine/Influence.cpp
        src/modules/acoustic/Internal/Engine/Interpolation.cpp
        src/modules/acoustic/Internal/Engine/Pchip.cpp
        src/modules/acoustic/Internal/Engine/SoundSpeed.cpp
        src/modules/acoustic/Internal/Engine/Spline.cpp
        src/modules/acoustic/Internal/Engine/Step.cpp
        src/modules/acoustic/Internal/Engine/Trace.cpp
        src/modules/acoustic/Internal/Engine/VerticalArray.cpp
        src/modules/acoustic/Internal/SectionSolve.cpp
        src/modules/acoustic/Internal/SectionSolveBudget.cpp
        src/modules/acoustic/Internal/SectionSolveInput.cpp
        src/modules/acoustic/Internal/SectionSolvePostprocess.cpp
        src/modules/acoustic/TlSolver.cpp
    HEADERS
        src/modules/acoustic/TlSolver.h
    PRIVATE_HEADERS
        src/modules/acoustic/Internal/Engine/Attenuation.h
        src/modules/acoustic/Internal/Engine/Boundary.h
        src/modules/acoustic/Internal/Engine/EngineParameters.h
        src/modules/acoustic/Internal/Engine/Influence.h
        src/modules/acoustic/Internal/Engine/Interpolation.h
        src/modules/acoustic/Internal/Engine/Pchip.h
        src/modules/acoustic/Internal/Engine/SoundSpeed.h
        src/modules/acoustic/Internal/Engine/Spline.h
        src/modules/acoustic/Internal/Engine/Step.h
        src/modules/acoustic/Internal/Engine/Trace.h
        src/modules/acoustic/Internal/Engine/VerticalArray.h
        src/modules/acoustic/Internal/SectionSolve.h
)
dcp_register_module(dcp_acoustic_types modules.acoustic values
    HEADERS
        src/modules/acoustic/AcousticMedium.h
        src/modules/acoustic/CalculationPlan.h
        src/modules/acoustic/Contract/CalculationParameters.h
        src/modules/acoustic/Contract/CalculationRequest.h
        src/modules/acoustic/Contract/EnvironmentOptions.h
        src/modules/acoustic/Contract/MediumTypes.h
        src/modules/acoustic/Contract/Provenance.h
        src/modules/acoustic/Contract/ResultAssembler.h
        src/modules/acoustic/Contract/SectionMessages.h
        src/modules/acoustic/Contract/SolverParameters.h
        src/modules/acoustic/Contract/TlResult.h
        src/modules/acoustic/Contract/TlSection.h
        src/modules/acoustic/FieldComposition.h
        src/modules/acoustic/InputContract.h
        src/modules/acoustic/PreparationRecord.h
        src/modules/acoustic/SectionField.h
        src/modules/acoustic/SectionInput.h
)
dcp_register_module(dcp_config infra.config utility
    SOURCES
        src/infra/config/YamlReader.cpp
    HEADERS
        src/infra/config/YamlReader.h
)
dcp_register_module(dcp_payload payload state
    SOURCES
        src/payload/FileStore.cpp
        src/payload/Payload.cpp
        src/payload/Sha256.cpp
    HEADERS
        src/payload/FileStore.h
        src/payload/Payload.h
    PRIVATE_HEADERS
        src/payload/Sha256.h
)
dcp_register_module(dcp_data_store data state
    SOURCES
        src/data/BlobStore.cpp
        src/data/DataDigest.cpp
        src/data/DataFailure.cpp
        src/data/DataReadLease.cpp
        src/data/ProducerDataStore.cpp
    HEADERS
        src/data/BlobStore.h
        src/data/DataDigest.h
        src/data/DataOptions.h
        src/data/DataFailure.h
        src/data/DataReadLease.h
        src/data/ProducerDataStore.h
)
dcp_register_module(dcp_data_transport data transport
    SOURCES
        src/data/DataClient.cpp
        src/data/DataProducerRpc.cpp
        src/data/DataRpcCodec.cpp
    HEADERS
        src/data/DataClient.h
        src/data/DataRpcCodec.h
        src/data/DataProducerRpc.h
)
dcp_register_module(dcp_environment modules.environment domain
    SOURCES
        src/modules/environment/DatasetSpec.cpp
        src/modules/environment/EnvironmentReader.cpp
        src/modules/environment/SectionSampling.cpp
    HEADERS
        src/modules/environment/EnvironmentReader.h
        src/modules/environment/SectionSampling.h
)
dcp_register_module(dcp_environment_types modules.environment values
    HEADERS
        src/modules/environment/Contract/DatasetSelection.h
        src/modules/environment/DatasetSpec.h
        src/modules/environment/EnvironmentTypes.h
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
        src/transport/ExecutionV7Codec.cpp
    HEADERS
        src/transport/ExecutionV7Codec.h
)
dcp_register_module(dcp_execution_contract contracts values
    SOURCES
        src/contracts/ExecutionContract.cpp
        src/contracts/PayloadContract.cpp
        src/contracts/PluginContract.cpp
        src/contracts/ValueFormat.cpp
    HEADERS
        src/contracts/ExecutionContract.h
        src/contracts/PayloadContract.h
        src/contracts/PluginContract.h
        src/contracts/ValueFormat.h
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
dcp_register_module(dcp_model plugins.model assembly
    SOURCES
        src/plugins/model/ModelMain.cpp
)
dcp_register_module(dcp_model_adapter plugins.model domain
    SOURCES
        src/plugins/model/ModelExecutor.cpp
        src/plugins/model/ModelLibrary.cpp
        src/plugins/model/ModelPackage.cpp
    HEADERS
        src/plugins/model/ModelExecutor.h
        src/plugins/model/ModelLibrary.h
        src/plugins/model/ModelPackage.h
        src/plugins/model/ModelContract.h
)
dcp_register_module(dcp_net infra.net utility
    SOURCES
        src/infra/net/Endpoint.cpp
    HEADERS
        src/infra/net/Endpoint.h
)
dcp_register_module(dcp_platform platform.application assembly
    SOURCES
        src/platform/application/PlatformMain.cpp
)
dcp_register_module(dcp_platform_api platform.api transport
    SOURCES
        src/platform/api/HttpGateway.cpp
        src/platform/api/HttpServer.cpp
    HEADERS
        src/platform/api/HttpGateway.h
        src/platform/api/DataStatistics.h
        src/platform/api/HttpServer.h
        src/platform/api/HttpServerOptions.h
)
dcp_register_module(dcp_platform_application platform.application assembly
    SOURCES
        src/platform/application/ControlRuntime.cpp
        src/platform/application/ExecutionRuntime.cpp
        src/platform/application/PlatformApp.cpp
        src/platform/application/PlatformConfig.cpp
        src/platform/application/PlatformGeneration.cpp
    HEADERS
        src/platform/application/PlatformApp.h
        src/platform/application/PlatformOptions.h
    PRIVATE_HEADERS
        src/platform/application/ControlRuntime.h
        src/platform/application/ExecutionRuntime.h
        src/platform/application/PlatformGeneration.h
)
dcp_register_module(dcp_platform_execution platform.execution state
    SOURCES
        src/platform/execution/NodeExecutionService.cpp
        src/platform/execution/PluginDirectory.cpp
        src/platform/execution/PluginRegistration.cpp
        src/platform/execution/PluginService.cpp
    HEADERS
        src/platform/execution/NodeExecutionService.h
        src/platform/execution/PluginDirectory.h
        src/platform/execution/PluginRegistration.h
        src/platform/execution/PluginService.h
)
dcp_register_module(dcp_platform_execution_transport platform.execution transport
    SOURCES
        src/platform/execution/NodeExecutionRpc.cpp
        src/platform/execution/PluginClient.cpp
        src/platform/execution/PluginInvocationRpc.cpp
        src/platform/execution/PluginRegistrationRpc.cpp
    HEADERS
        src/platform/execution/NodeExecutionRpc.h
        src/platform/execution/PluginClient.h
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
        src/platform/job/JobService.cpp
        src/platform/job/TaskCoordinator.cpp
    HEADERS
        src/platform/job/JobExecutor.h
        src/platform/job/JobRegistry.h
        src/platform/job/JobResultStore.h
        src/platform/job/JobService.h
        src/platform/job/TaskCoordinator.h
        src/platform/job/TaskExecutionPort.h
)
dcp_register_module(dcp_platform_job_transport platform.job transport
    SOURCES
        src/platform/job/NodeExecutionClient.cpp
        src/platform/job/TaskControlRpc.cpp
    HEADERS
        src/platform/job/NodeExecutionClient.h
        src/platform/job/TaskControlRpc.h
)
dcp_register_module(dcp_platform_job_values platform.job values
    SOURCES
        src/platform/job/JobTable.cpp
        src/platform/job/TaskTree.cpp
    HEADERS
        src/platform/job/JobOptions.h
        src/platform/job/JobTable.h
        src/platform/job/JobTypes.h
        src/platform/job/TaskCoordinatorOptions.h
        src/platform/job/TaskTree.h
        src/platform/job/TaskTypes.h
)
dcp_register_module(dcp_platform_node platform.node state
    SOURCES
        src/platform/node/NodeRegistration.cpp
        src/platform/node/NodeReservation.cpp
        src/platform/node/NodeService.cpp
        src/platform/node/NodeSession.cpp
    HEADERS
        src/platform/node/NodeRegistration.h
        src/platform/node/NodeReservation.h
        src/platform/node/NodeService.h
        src/platform/node/NodeSession.h
    PRIVATE_HEADERS
        src/platform/node/NodeDirectoryOwner.h
)
dcp_register_module(dcp_platform_node_transport platform.node transport
    SOURCES
        src/platform/node/DataResolverRpc.cpp
        src/platform/node/NodeControlClient.cpp
        src/platform/node/NodeControlRpc.cpp
        src/platform/node/NodeProbeClient.cpp
        src/platform/node/TaskControlRpcBinding.cpp
    HEADERS
        src/platform/node/NodeControlClient.h
        src/platform/node/NodeControlRpc.h
        src/platform/node/NodeProbeClient.h
        src/platform/node/DataResolverRpc.h
        src/platform/node/TaskControlRpcBinding.h
)
dcp_register_module(dcp_platform_node_values platform.node values
    SOURCES
        src/platform/node/NodeDirectory.cpp
    HEADERS
        src/platform/node/NodeControlClientOptions.h
        src/platform/node/NodeDirectory.h
        src/platform/node/NodeOptions.h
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
dcp_register_module(dcp_plugin_api plugins.framework values
    SOURCES
        src/plugins/framework/execution/WorkflowContext.cpp
    HEADERS
        src/plugins/framework/PluginExecutionContext.h
        src/plugins/framework/PluginExecutor.h
        src/plugins/framework/ExecutorOutcome.h
        src/plugins/framework/WorkflowContext.h
)
dcp_register_module(dcp_plugin_application plugins.framework assembly
    SOURCES
        src/plugins/framework/application/PluginHostApp.cpp
        src/plugins/framework/application/PluginHostGeneration.cpp
        src/plugins/framework/application/PluginProcessMain.cpp
        src/plugins/framework/application/PluginProcessOptions.cpp
    HEADERS
        src/plugins/framework/application/HostProcessExitGuard.h
        src/plugins/framework/application/PluginHostApp.h
        src/plugins/framework/application/PluginProcessOptions.h
        src/plugins/framework/application/PluginProcessMain.h
    PRIVATE_HEADERS
        src/plugins/framework/application/PluginHostGeneration.h
)
dcp_register_module(dcp_plugin_identity_resolver plugins.framework domain
    SOURCES
        src/plugins/framework/application/PluginIdentityResolver.cpp
    HEADERS
        src/plugins/framework/application/PluginIdentityResolver.h
)
dcp_register_module(dcp_plugin_probe tools.plugin_probe transport
    SOURCES
        src/tools/plugin_probe/PluginProbeMain.cpp
)
dcp_register_module(dcp_plugin_registration plugins.framework state
    SOURCES
        src/plugins/framework/registration/RegistrationSession.cpp
    HEADERS
        src/plugins/framework/registration/RegistrationSession.h
)
dcp_register_module(dcp_plugin_registration_rpc plugins.framework transport
    SOURCES
        src/plugins/framework/registration/PluginRegistrationClient.cpp
    HEADERS
        src/plugins/framework/registration/PluginRegistrationClient.h
)
dcp_register_module(dcp_plugin_rpc plugins.framework transport
    SOURCES
        src/plugins/framework/execution/PluginRuntimeRpc.cpp
        src/plugins/framework/execution/PluginTaskRpcBinding.cpp
    HEADERS
        src/plugins/framework/execution/PluginRuntimeRpc.h
        src/plugins/framework/execution/PluginTaskRpcBinding.h
)
dcp_register_module(dcp_plugin_runtime plugins.framework state
    SOURCES
        src/plugins/framework/execution/ChildCallGateway.cpp
        src/plugins/framework/execution/ComputeRuntime.cpp
        src/plugins/framework/execution/ExecutionTracker.cpp
        src/plugins/framework/execution/ExecutorResultPolicy.cpp
        src/plugins/framework/execution/PluginRuntime.cpp
        src/plugins/framework/execution/RuntimeActivity.cpp
        src/plugins/framework/execution/RuntimeAdmission.cpp
        src/plugins/framework/execution/RuntimeDrain.cpp
        src/plugins/framework/execution/WorkflowRuntime.cpp
    HEADERS
        src/plugins/framework/execution/ChildCallGateway.h
        src/plugins/framework/execution/ComputeRuntime.h
        src/plugins/framework/execution/ExecutionTracker.h
        src/plugins/framework/execution/PluginExecutionLimits.h
        src/plugins/framework/execution/DataExecutionFailure.h
        src/plugins/framework/execution/PluginRuntime.h
        src/plugins/framework/execution/PluginShutdown.h
        src/plugins/framework/execution/RuntimeActivity.h
        src/plugins/framework/execution/RuntimeAdmission.h
        src/plugins/framework/execution/RuntimeDrain.h
        src/plugins/framework/execution/WorkflowRuntime.h
    PRIVATE_HEADERS
        src/plugins/framework/execution/ExecutorResultPolicy.h
)

dcp_register_module(dcp_platform_execution_rpc_support platform.execution transport
    SOURCES src/platform/execution/ExecutionControlClient.cpp src/platform/execution/ExecutionTransportFailure.cpp
    HEADERS src/platform/execution/ExecutionControlClient.h src/platform/execution/ExecutionTransportFailure.h
)
dcp_register_module(dcp_platform_task_rpc_support platform.job transport
    SOURCES src/platform/job/TaskInvocationRpcSupport.cpp
    HEADERS src/platform/job/TaskInvocationRpcSupport.h
)
