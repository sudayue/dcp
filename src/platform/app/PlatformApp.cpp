#include "PlatformApp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "common/Data/rpc/DataClient.h"
#include "common/Data/rpc/DataRpc.h"
#include "common/Protocol/ExecutionControlClient.h"
#include "common/Protocol/SubtaskClient.h"
#include "rpc/http/HttpGateway.h"
#include "rpc/node/MasterControlRpc.h"
#include "rpc/node/MasterSession.h"
#include "rpc/node/WorkerClient.h"
#include "rpc/node/WorkerProbeClient.h"
#include "rpc/plugin/PluginClient.h"
#include "rpc/plugin/PluginRegistrationRpc.h"
#include "rpc/task/TaskInvocationRpc.h"
#include "rpc/task/WorkerExecutionRpc.h"
#include "runtime/execution/PluginDirectory.h"
#include "runtime/execution/PluginService.h"
#include "runtime/job/JobRegistry.h"
#include "runtime/job/JobService.h"
#include "runtime/node/NodeSession.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"
#include "runtime/task/TaskService.h"

namespace dcp {
namespace {
bool HasControl(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kControl;
}

bool HasExecution(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kExecution;
}
}  // namespace

struct PlatformApp::Impl
{
    struct Components
    {
        bool admissionsClosed = false;  ///< 生命周期锁下的独立准入事实；资源仍持有至 Stop。
        std::string instanceId = GenerateUuidV4();
        std::shared_ptr<data::ProducerDataStore> dataStore;
        std::shared_ptr<data::DataClient> dataClient;
        std::unique_ptr<data::DataProducerRpc> dataRpc;
        std::unique_ptr<data::DataResolverRpc> dataResolver;
        std::atomic<std::uint64_t> localDispatches{0};
        std::unique_ptr<brpc::Server> rpc;
        bool rpcStarted = false;
        std::unique_ptr<RuntimeDb> projection;
        std::unique_ptr<JobResultStore> results;
        std::unique_ptr<JobRegistry> jobs;
        std::unique_ptr<WorkerClient> nodeClient;
        std::unique_ptr<WorkerProbeClient> nodeProbe;
        std::unique_ptr<WorkerService> nodes;
        std::unique_ptr<JobService> dispatcher;
        std::unique_ptr<HttpGateway> gateway;
        std::unique_ptr<HttpServer> http;
        std::unique_ptr<MasterControlRpc> controlRpc;
        std::unique_ptr<PluginDirectory> plugins;
        std::unique_ptr<PluginClient> pluginClient;
        std::unique_ptr<PluginService> pluginService;
        std::unique_ptr<TaskService> tasks;
        std::unique_ptr<TaskCoordinator> coordinator;
        std::unique_ptr<SubtaskClient> childProxy;
        std::unique_ptr<TaskInvocationRpc> childRpc;
        std::unique_ptr<TaskControlRpc> childControlRpc;
        std::unique_ptr<PluginRegistrationRpc> registrationRpc;
        std::unique_ptr<WorkerExecutionRpc> executionRpc;
        std::unique_ptr<MasterSession> remoteSession;
        std::atomic<MasterSession*> reportTarget{nullptr};
        std::unique_ptr<NodeSession> localSession;
        std::atomic<NodeSession*> localReportTarget{nullptr};
        std::chrono::milliseconds shutdownTimeout{5000};

        void Notify()
        {
            if (auto* target = reportTarget.load(std::memory_order_acquire)) {
                target->NotifyPluginsChanged();
            }
            if (auto* target = localReportTarget.load(std::memory_order_acquire)) {
                target->NotifyPluginsChanged();
            }
        }
    };

    explicit Impl(PlatformOptions value)
        : options(std::move(value))
    {
        ValidatePlatformOptions(options);
    }

    void Build(Components& current)
    {
        auto* components = &current;
        current.shutdownTimeout = options.shutdownTimeout;
        current.rpc = std::make_unique<brpc::Server>();
        data::ProducerDataOptions dataOptions;
        dataOptions.storage.directory = options.temporaryDataDirectory / current.instanceId;
        dataOptions.storage.maxTotalBytes = options.maxTemporaryDataBytes;
        dataOptions.storage.maxResultBytes = options.maxInputBytes;
        dataOptions.storage.minFreeBytes = options.results.minFreeBytes;
        current.dataStore = std::make_shared<data::ProducerDataStore>(current.instanceId, std::move(dataOptions));
        current.dataClient = std::make_shared<data::DataClient>(options.rpcEndpoint);
        current.dataRpc = std::make_unique<data::DataProducerRpc>(*current.dataStore, current.instanceId);
        current.dataResolver = std::make_unique<data::DataResolverRpc>(
            current.instanceId,
            [components, endpoint = options.rpcEndpoint,
             control = options.controlEndpoint](const data::DataReference& reference) -> std::optional<std::string> {
                if (reference.nodeInstanceId == components->instanceId &&
                    reference.producerInstanceId == components->instanceId) {
                    return endpoint;
                }
                if (components->nodes) {
                    return components->nodes->ResolveDataProducer(
                        reference.nodeInstanceId, reference.producerInstanceId
                    );
                }
                const auto* session = components->reportTarget.load(std::memory_order_acquire);
                if (!session) {
                    return std::nullopt;
                }
                std::string error;
                return data::DataClient::ResolveProducer(
                    control, session->ControlInstanceId(), reference,
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(500), error
                );
            }
        );
        if (current.rpc->AddService(current.dataRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            current.rpc->AddService(current.dataResolver.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            throw std::runtime_error("Platform通用数据服务注册失败");
        }
        if (HasExecution(options.role)) {
            current.plugins = std::make_unique<PluginDirectory>(
                PluginDirectoryOptions{options.pluginHeartbeatTimeout, {}, options.maxInputBytes}
            );
            PluginClientOptions client;
            client.connectTimeoutMs = options.pluginRpc.connectTimeoutMs;
            client.rpcTimeoutMs = options.pluginRpc.rpcTimeoutMs;
            client.probeTimeout = options.pluginRpc.probeTimeout;
            client.isCurrent = [components](const worker::RuntimeToken& token) {
                return components->plugins->Contains(token);
            };
            current.pluginClient = std::make_unique<PluginClient>(client);
            PluginServiceOptions service;
            service.removedCallback = [components](const worker::PluginRemoved& removed) {
                components->pluginClient->RemoveChannel({removed.instance.instanceId, removed.instance.rpcEndpoint});
            };
            service.pluginsChangedCallback = [components] { components->Notify(); };
            service.stoppingCallback = [components] { components->pluginClient->ClearChannels(); };
            current.pluginService = std::make_unique<PluginService>(
                service, *current.plugins,
                [components](
                    worker::PluginTarget target, execution_contract::ExecutionInvocation invocation,
                    worker::TimePoint deadline, execution_contract::ExecutionDone done
                ) {
                    components->pluginClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            );
            current.tasks = std::make_unique<TaskService>(
                TaskServiceOptions{
                    options.maxLiveSessions, options.taskLimits.maxComputeInvocations,
                    options.taskLimits.maxTaskRecords, options.shutdownTimeout
                },
                *current.pluginService
            );
            current.tasks->ConfigureScopes(
                current.instanceId,
                [components, role = options.role] {
                    if (role == PlatformRole::kCombined) {
                        return components->instanceId;
                    }
                    const auto* session = components->reportTarget.load(std::memory_order_acquire);
                    return session ? session->ControlInstanceId() : std::string{};
                },
                [components](execution_contract::ExecutionInvocation& invocation) {
                    if (components->coordinator) {
                        return components->coordinator->AuthorizeExecution(
                            invocation, invocation.request.input.ByteSize()
                        );
                    }
                    return components->childProxy->AuthorizeExecution(invocation);
                }
            );
            auto reports = options.role == PlatformRole::kExecution
                               ? std::make_shared<ExecutionControlClient>(
                                     options.controlEndpoint, ExecutionControlDestination::kControl
                                 )
                               : nullptr;
            current.tasks->ConfigureLifecycle(
                [](const worker::RuntimeToken& token, const execution_contract::TaskScope& scope) {
                    return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin).Query(scope);
                },
                [](const worker::RuntimeToken& token, const execution_contract::TaskScope& scope,
                   execution_contract::ExecutionCode reason) {
                    return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                        .Cancel(scope, reason);
                },
                [components, reports](const execution_contract::ExecutionState& state) {
                    if (components->coordinator) {
                        return components->coordinator->ReportExecutionState(state);
                    }
                    return reports && reports->Report(state);
                }
            );
            current.registrationRpc = std::make_unique<PluginRegistrationRpc>(
                *current.pluginService,
                [components](const std::string& endpoint) { return components->pluginClient->Probe(endpoint); }
            );
            current.registrationRpc->SetAllowedEndpointHosts(options.allowedPluginEndpointHosts);
            current.executionRpc =
                std::make_unique<WorkerExecutionRpc>(*current.tasks, current.instanceId, options.maxInputBytes);
            if (current.rpc->AddService(current.registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
                current.rpc->AddService(current.executionRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 执行服务注册失败");
            }
        }
        if (HasControl(options.role)) {
            current.projection = std::make_unique<RuntimeDb>(options.projection);
            if (current.projection->Initialize(static_cast<int>(getpid())) == RuntimeDbInitResult::kOwnerConflict) {
                throw std::runtime_error("Platform 投影目录已有活跃 owner");
            }
            current.results = std::make_unique<JobResultStore>(options.results);
            current.jobs = std::make_unique<JobRegistry>(
                options.jobs, *current.results,
                [components](
                    const std::string& jobId, const execution_contract::ExecutionPayload& payload,
                    JobTimePoint deadline, std::string& error
                ) {
                    if (payload.IsInline()) {
                        return components->results->Publish(jobId, payload.InlineData(), error);
                    }
                    const auto stop = [components, jobId] {
                        const auto currentJob = components->jobs->FindJob(jobId);
                        return !currentJob || currentJob->state != JobState::kPublishing;
                    };
                    auto acquired =
                        components->dataClient->Acquire(*payload.Reference(), components->instanceId, deadline, stop);
                    if (auto* failure = std::get_if<data::DataFailure>(&acquired)) {
                        error = failure->message;
                        return false;
                    }
                    auto& lease = std::get<data::DataReadLease>(acquired);
                    return components->results->Publish(
                        jobId, payload.ByteSize(),
                        [&lease](
                            std::size_t offset, char* buffer, std::size_t length, std::size_t& read,
                            std::string& message
                        ) { return lease.Read(offset, buffer, length, read, message); },
                        error, lease.Reference().sha256
                    );
                }
            );
            current.nodeClient = std::make_unique<WorkerClient>(
                WorkerClientOptions{options.nodeRpc.connectTimeoutMs, options.nodeRpc.rpcTimeoutMs}
            );
            current.nodeProbe = std::make_unique<WorkerProbeClient>(WorkerProbeClientOptions{
                options.nodeRpc.connectTimeoutMs, static_cast<int>(options.nodeRpc.probeTimeout.count())
            });
            auto nodes = options.nodes;
            nodes.sessionRemovedCallback = [components](const WorkerSession& session) {
                components->nodeClient->RemoveChannel({session.endpoint, session.instanceId});
            };
            current.nodes = std::make_unique<WorkerService>(nodes, *current.projection);
            JobExecutionPort execution;
            const auto endpoint = options.rpcEndpoint;
            execution.execute = [components, endpoint](
                                    WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation,
                                    JobTimePoint deadline, execution_contract::ExecutionDone done
                                ) {
                if (invocation.request.input.IsInline() && invocation.request.input.ByteSize() > data::kInlineBytes) {
                    auto lifetime = std::make_shared<execution_contract::ExecutionDone>(done);
                    if (auto failure = components->dataStore->Externalize(
                            invocation.request.input, components->instanceId, deadline, std::move(lifetime),
                            invocation.request.scope
                        )) {
                        done(execution_contract::ExecutionOutcome::Rejected(
                            execution_contract::ExecutionCode::kUnavailable, "根输入数据发布失败：" + failure->message
                        ));
                        return;
                    }
                }
                if (components->tasks && target.endpoint == endpoint &&
                    target.workerInstanceId == components->instanceId) {
                    ++components->localDispatches;
                    invocation.expectedPluginInstanceId = target.pluginInstanceId;
                    components->tasks->ExecuteAsync(std::move(invocation), deadline, std::move(done));
                } else {
                    components->nodeClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            };
            current.coordinator = std::make_unique<TaskCoordinator>(
                current.instanceId, *current.nodes, execution, options.taskDependencies, options.taskLimits
            );
            current.coordinator->ConfigureLifecycle([components, endpoint](
                                                        const WorkerDispatchTarget& target,
                                                        const execution_contract::TaskScope& scope,
                                                        execution_contract::ExecutionCode reason
                                                    ) {
                if (components->tasks && target.endpoint == endpoint &&
                    scope.nodeInstanceId == components->instanceId) {
                    return components->tasks->CancelExecution(scope, reason);
                }
                return ExecutionControlClient(target.endpoint, ExecutionControlDestination::kNode)
                    .Cancel(scope, reason);
            });
            JobExecutionPort rootExecution;
            rootExecution.execute = [components](
                                        WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation,
                                        JobTimePoint deadline, execution_contract::ExecutionDone done
                                    ) {
                components->coordinator->ExecuteRoot(
                    std::move(target), std::move(invocation), deadline, std::move(done)
                );
            };
            rootExecution.admitRoot = [components](
                                          const std::string& id, execution_contract::ExecutionInvocation& invocation,
                                          JobTimePoint deadline
                                      ) { return components->coordinator->AdmitRoot(id, invocation, deadline); };
            rootExecution.finishRoot = [components](const std::string& id) { components->coordinator->FinishRoot(id); };
            rootExecution.cancelRoot = [components](const std::string& id, execution_contract::ExecutionCode reason) {
                components->dataStore->CancelRoot(id);
                components->coordinator->CancelRoot(id, reason);
            };
            rootExecution.taskSnapshot = [components] { return components->coordinator->Snapshot(); };
            rootExecution.rootProgress = [components](const std::string& jobId) {
                return components->coordinator->RootProgress(jobId);
            };
            rootExecution.dataSnapshot = [components] {
                auto snapshot = components->dataRpc->Snapshot();
                const auto stored = components->dataStore->Snapshot();
                const auto client = components->dataClient->Snapshot();
                snapshot.storedBytes = stored.storage.usedBytes;
                snapshot.objects = stored.objects;
                snapshot.leases = stored.leases;
                snapshot.clientTransfers = client.activeTransfers;
                snapshot.bytesRead = client.bytesRead;
                return snapshot;
            };
            current.dispatcher =
                std::make_unique<JobService>(*current.jobs, *current.nodes, std::move(rootExecution), options.dispatch);
            current.gateway = std::make_unique<HttpGateway>(*current.nodes, *current.dispatcher, *current.results);
            current.http = std::make_unique<HttpServer>(options.http);
            current.http->SetReady(false);
            current.gateway->RegisterRoutes(*current.http);
            current.controlRpc = std::make_unique<MasterControlRpc>(
                *current.nodes,
                [components, endpoint](const std::string& target) {
                    if (components->tasks && target == endpoint) {
                        return WorkerProbeResult{
                            true,
                            components->instanceId,
                            static_cast<std::uint32_t>(components->tasks->MaxTaskCount()),
                            {}
                        };
                    }
                    return components->nodeProbe->Probe(target);
                },
                current.instanceId
            );
            current.childControlRpc =
                std::make_unique<TaskControlRpc>(*current.coordinator, current.instanceId, options.maxInputBytes);
            if (current.rpc->AddService(current.controlRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 控制服务注册失败");
            }
            if (current.rpc->AddService(current.childControlRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 子调用控制服务注册失败");
            }
        }
        if (HasExecution(options.role)) {
            if (options.role == PlatformRole::kExecution) {
                current.childProxy = std::make_unique<SubtaskClient>(
                    options.controlEndpoint, TaskRpcDestination::kControl, options.nodeRpc.rpcTimeoutMs
                );
            }
            execution_contract::ChildInvokePort invoke = [components](
                                                             execution_contract::ExecutionInvocation invocation,
                                                             JobTimePoint deadline, execution_contract::ChildDone done
                                                         ) {
                if (components->coordinator) {
                    components->coordinator->InvokeChild(std::move(invocation), deadline, std::move(done));
                } else {
                    components->childProxy->InvokeAsync(std::move(invocation), deadline, std::move(done));
                }
            };
            current.childRpc = std::make_unique<TaskInvocationRpc>(
                *current.tasks, current.instanceId, std::move(invoke), options.maxInputBytes,
                [components, control = options.controlEndpoint](
                    const execution_contract::TaskScope& scope, const std::string& requestId
                ) {
                    if (components->coordinator) {
                        return components->coordinator->CancelChild(scope, requestId);
                    }
                    return ExecutionControlClient(control, ExecutionControlDestination::kControl)
                        .CancelChild(scope, requestId);
                }
            );
            if (current.rpc->AddService(current.childRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 本机子调用服务注册失败");
            }
        }
    }

    void StartComponents(Components& current)
    {
        if (current.pluginService) {
            CheckStartStage(PlatformStartStage::kPluginDirectory);
            if (!current.pluginService->Start()) {
                throw std::runtime_error("Platform 插件目录启动失败");
            }
            CheckStartStage(PlatformStartStage::kTaskService);
            if (!current.tasks->Start()) {
                throw std::runtime_error("Platform 执行能力启动失败");
            }
        }
        CheckStartStage(PlatformStartStage::kControl);
        if (current.nodes && (!current.nodes->Start() || !current.dispatcher->Start())) {
            throw std::runtime_error("Platform 控制能力启动失败");
        }
        brpc::ServerOptions rpcOptions;
        CheckStartStage(PlatformStartStage::kRpc);
        rpcOptions.num_threads = static_cast<int>(options.rpcThreads);
        if (current.rpc->Start(options.rpcEndpoint.c_str(), &rpcOptions) != 0) {
            throw std::runtime_error("Platform RPC endpoint 监听失败");
        }
        current.rpcStarted = true;
        if (current.executionRpc) {
            current.executionRpc->SetReady(true);
        }
        CheckStartStage(PlatformStartStage::kRegistration);
        if (options.role == PlatformRole::kCombined) {
            NodeSessionOptions session;
            session.session = {options.rpcEndpoint, current.instanceId};
            session.capacity = static_cast<std::uint32_t>(options.maxLiveSessions);
            session.heartbeatInterval = options.registration.heartbeatInterval;
            NodeSessionPorts ports;
            ports.registerNode =
                [&current](const WorkerSession& identity, std::uint32_t capacity) -> std::optional<std::string> {
                if (!current.nodes->RegisterWorker(identity.endpoint, identity.instanceId, capacity).accepted) {
                    return std::nullopt;
                }
                return current.instanceId;
            };
            ports.heartbeat = [&current](const WorkerSession& identity) {
                return current.nodes->TouchWorker(identity);
            };
            ports.report = [&current](const WorkerPluginReport& report) {
                return current.nodes->ApplyReleaseReport(report).accepted;
            };
            current.localSession = std::make_unique<NodeSession>(std::move(session), std::move(ports));
            current.localReportTarget.store(current.localSession.get(), std::memory_order_release);
            if (!current.localSession->Start(*current.pluginService)) {
                throw std::runtime_error("Platform本地节点会话启动失败");
            }
        } else if (options.role == PlatformRole::kExecution) {
            MasterSessionOptions session;
            session.masterAddress = options.controlEndpoint;
            session.workerEndpoint = options.rpcEndpoint;
            session.workerInstanceId = current.instanceId;
            session.maxConcurrency = static_cast<int>(options.maxLiveSessions);
            session.policy = options.registration;
            current.remoteSession = std::make_unique<MasterSession>(session);
            current.reportTarget.store(current.remoteSession.get(), std::memory_order_release);
            if (!current.remoteSession->Start(*current.pluginService)) {
                throw std::runtime_error("Platform 向控制节点登记失败");
            }
        }
        CheckStartStage(PlatformStartStage::kHttp);
        if (current.http && !current.http->Start(options.httpPort)) {
            throw std::runtime_error("Platform HTTP 监听失败");
        }
        CheckStartStage(PlatformStartStage::kReady);
        if (current.http) {
            current.http->SetReady(true);
            current.projection->SetReady(true);
        }
    }

    void CheckStartStage(PlatformStartStage stage) const
    {
        if (options.failStartStage && options.failStartStage(stage)) {
            throw std::runtime_error("Platform 启动阶段故障注入");
        }
    }

    static bool Drain(Components& current)
    {
        if (current.coordinator) {
            current.coordinator->Close();
        }
        if (current.dataClient) {
            current.dataClient->Close();
        }
        if (current.dataStore) {
            current.dataStore->Close();
        }
        if (current.childProxy) {
            current.childProxy->Close();
        }
        if (current.projection) {
            current.projection->SetReady(false);
        }
        if (current.http) {
            current.http->SetReady(false);
            current.http->Stop();
        }
        if (current.dispatcher) {
            current.dispatcher->Close();
        }
        if (current.executionRpc) {
            current.executionRpc->SetReady(false);
        }
        if (current.tasks) {
            current.tasks->Close();
        }
        if (current.dispatcher) {
            current.dispatcher->Stop();
        }
        if (current.tasks) {
            if (!current.tasks->Stop()) {
                ERRLOG("Platform实际执行未排空，保留状态监听与组件并拒绝重启");
                return false;
            }
        }
        if (current.coordinator && !current.coordinator->WaitDrained(std::chrono::seconds(5))) {
            ERRLOG("Platform控制端仍有未知执行或传输借用，保留状态监听和真实信用");
            return false;
        }
        if (current.rpcStarted) {
            current.rpc->Stop(0);
        }
        if (current.rpcStarted) {
            current.rpc->Join();
        }
        if (current.childProxy && !current.childProxy->WaitDrained(current.shutdownTimeout)) {
            ERRLOG("Platform 子调用代理尾部未在停止期限内排空，保留组件并拒绝重启");
            return false;
        }
        if (current.http) {
            current.http->Join();
        }
        if (current.dataClient && !current.dataClient->WaitDrained(std::chrono::seconds(5))) {
            ERRLOG("Platform数据传输尾部未排空");
            return false;
        }
        if (current.remoteSession) {
            current.remoteSession->Stop();
        }
        if (current.localSession) {
            current.localSession->Stop();
        }
        current.localReportTarget.store(nullptr, std::memory_order_release);
        current.reportTarget.store(nullptr, std::memory_order_release);
        if (current.pluginService) {
            current.pluginService->Stop();
        }
        if (current.nodes) {
            current.nodes->Stop();
        }
        if (current.projection) {
            current.projection->Close();
        }
        current.rpc.reset();
        return true;
    }

    PlatformOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    bool stopping = false;
    bool closePending = false;  ///< Close 锁外借用组件时，Stop 必须等待借用结束再排空/释放。
    std::uint64_t generation = 0;
    std::uint64_t drainedGeneration = 0;
    std::uint64_t stopAttempt = 0;
    std::uint64_t completedStopAttempt = 0;
    bool lastStopClean = true;
    std::unique_ptr<Components> components;
};

PlatformApp::PlatformApp(PlatformOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}

PlatformApp::~PlatformApp()
{
    if (!Stop()) {
        ERRLOG("Platform析构时仍有借用资源，以失败退出保障阻止提前销毁");
        std::_Exit(2);
    }
}

bool PlatformApp::Start()
{
    std::string error;
    if (Start(error)) {
        return true;
    }
    ERRLOG("Platform 启动失败：%s", error.c_str());
    return false;
}

SubtaskClient& PlatformApp::ChildProxy()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->components || !m_impl->components->childProxy) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return *m_impl->components->childProxy;
}

void PlatformApp::Close()
{
    Impl::Components* current;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->components || m_impl->components->admissionsClosed) {
            return;
        }
        current = m_impl->components.get();
        current->admissionsClosed = true;
        m_impl->closePending = true;
    }
    try {
        // Close 可以同步交付排队任务的完成通知；通知不能在 App 生命周期锁内执行。
        if (current->http) {
            current->http->SetReady(false);
            current->http->Stop();
            current->dispatcher->Close();
            current->projection->SetReady(false);
        }
        if (current->executionRpc) {
            current->executionRpc->SetReady(false);
            current->tasks->Close();
        }
    } catch (...) {
        ERRLOG("Platform 关闭准入异常，Stop 仍将排空已持有资源");
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->closePending = false;
    m_impl->condition.notify_all();
}

bool PlatformApp::Start(std::string& error)
{
    static std::once_flag transportConfigured;
    std::call_once(transportConfigured, [] {
        // 统一组合根不调用旧 App，因此也直接建立大结果的传输上限。
        constexpr auto kMaxBodyBytes = 512ULL * 1024 * 1024;
        if (brpc::FLAGS_max_body_size < kMaxBodyBytes) {
            brpc::FLAGS_max_body_size = kMaxBodyBytes;
        }
    });
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    m_impl->condition.wait(lock, [this] { return !m_impl->stopping; });
    error.clear();
    if (m_impl->components) {
        if (m_impl->components->admissionsClosed) {
            error = "Platform 准入已关闭，须先 Stop 排空再启动新一代";
            return false;
        }
        return true;
    }
    auto components = std::make_unique<Impl::Components>();
    try {
        m_impl->Build(*components);
        m_impl->StartComponents(*components);
        m_impl->components = std::move(components);
        ++m_impl->generation;
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "Platform 启动发生未知异常";
    }
    Impl::Drain(*components);
    return false;
}

bool PlatformApp::Stop()
{
    std::unique_ptr<Impl::Components> components;
    std::uint64_t generation;
    std::uint64_t attempt;
    {
        std::unique_lock<std::mutex> lock(m_impl->mutex);
        generation = m_impl->generation;
        if (m_impl->stopping) {
            // 等待这次 Stop 所见的旧代排空；重启抢先取得锁时也不能关闭新一代。
            const auto currentAttempt = m_impl->stopAttempt;
            m_impl->condition.wait(lock, [this, currentAttempt] {
                return m_impl->completedStopAttempt >= currentAttempt;
            });
            return m_impl->lastStopClean;
        }
        if (!m_impl->components) {
            return true;
        }
        m_impl->stopping = true;
        attempt = ++m_impl->stopAttempt;
        m_impl->condition.wait(lock, [this] { return !m_impl->closePending; });
        m_impl->components->admissionsClosed = true;
        components = std::move(m_impl->components);
    }
    if (m_impl->options.beforeStopDrain) {
        try {
            m_impl->options.beforeStopDrain();
        } catch (...) {
            WARNLOG("Platform 生命周期观察点异常，继续排空");
        }
    }
    const bool clean = Impl::Drain(*components);
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (clean) {
        components.reset();
    } else {
        m_impl->components = std::move(components);
    }
    m_impl->stopping = false;
    if (clean) {
        m_impl->drainedGeneration = generation;
    }
    m_impl->completedStopAttempt = attempt;
    m_impl->lastStopClean = clean;
    m_impl->condition.notify_all();
    return clean;
}

bool PlatformApp::RunUntilAskedToQuit()
{
    while (IsRunning() && !brpc::IsAskedToQuit()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return Stop();
}

bool PlatformApp::IsRunning() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->components && !m_impl->components->admissionsClosed;
}

std::string PlatformApp::InstanceId() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->components) {
        return m_impl->components->instanceId;
    }
    return {};
}

std::uint64_t PlatformApp::LocalDispatchCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->components) {
        return m_impl->components->localDispatches.load();
    }
    return 0;
}

bool PlatformApp::IsNodeRegistered(const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto& current = m_impl->components;
    return current && current->nodes && current->nodes->HasWorker(endpoint);
}

std::size_t PlatformApp::PluginChannelCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto& current = m_impl->components;
    return current && current->pluginClient ? current->pluginClient->ChannelCount() : 0;
}

std::vector<execution_contract::ExecutionState> PlatformApp::ExecutionStates() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto& current = m_impl->components;
    return current && current->tasks ? current->tasks->ExecutionStates()
                                     : std::vector<execution_contract::ExecutionState>{};
}

}  // namespace dcp
