#include "PlatformApp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <unistd.h>

#include "api/HttpGateway.h"
#include "api/HttpServer.h"
#include "data/DataClient.h"
#include "data/DataProducerRpc.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "job/JobRegistry.h"
#include "job/JobService.h"
#include "job/NodeExecutionClient.h"
#include "job/TaskControlRpc.h"
#include "node/DataResolverRpc.h"
#include "node/NodeControlClient.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "node/NodeSession.h"
#include "platform/execution/ExecutionControlClient.h"
#include "platform/node/TaskControlRpcBinding.h"
#include "projection/NodeProjection.h"
#include "projection/RuntimeDb.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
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
        std::unique_ptr<NodeProjection> nodeProjection;
        std::unique_ptr<JobResultStore> results;
        std::unique_ptr<JobRegistry> jobs;
        std::unique_ptr<NodeExecutionClient> nodeClient;
        std::unique_ptr<NodeProbeClient> nodeProbe;
        std::unique_ptr<NodeService> nodes;
        std::unique_ptr<JobService> dispatcher;
        std::unique_ptr<HttpGateway> gateway;
        std::unique_ptr<HttpServer> http;
        std::unique_ptr<NodeControlRpc> controlRpc;
        std::unique_ptr<PluginDirectory> plugins;
        std::unique_ptr<PluginClient> pluginClient;
        std::unique_ptr<PluginService> pluginService;
        std::unique_ptr<NodeExecutionService> tasks;
        std::unique_ptr<TaskCoordinator> coordinator;
        std::unique_ptr<TaskInvocationClient> childProxy;
        std::unique_ptr<PluginInvocationRpc> childRpc;
        std::unique_ptr<TaskControlRpc> childControlRpc;
        std::unique_ptr<PluginRegistrationRpc> registrationRpc;
        std::unique_ptr<NodeExecutionRpc> executionRpc;
        std::unique_ptr<NodeControlClient> nodeControlClient;
        std::unique_ptr<NodeSession> nodeSession;
        std::atomic<NodeSession*> reportTarget{nullptr};
        std::chrono::milliseconds shutdownTimeout{5000};

        void Notify()
        {
            if (auto* target = reportTarget.load(std::memory_order_acquire)) {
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
        if (options.role == PlatformRole::kExecution) {
            auto session = options.nodeControlRpc;
            session.controlEndpoint = options.controlEndpoint;
            current.nodeControlClient = std::make_unique<NodeControlClient>(session);
            NodeSessionOptions nodeSession;
            nodeSession.session = {options.rpcEndpoint, current.instanceId};
            nodeSession.capacity = static_cast<std::uint32_t>(options.maxLiveSessions);
            nodeSession.heartbeatInterval = options.registration.heartbeatInterval;
            current.nodeSession = std::make_unique<NodeSession>(nodeSession, current.nodeControlClient->Ports());
            current.reportTarget.store(current.nodeSession.get(), std::memory_order_release);
        }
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
        if (current.rpc->AddService(current.dataRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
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
            client.isCurrent = [components](const node_execution::RuntimeToken& token) {
                return components->plugins->Contains(token);
            };
            current.pluginClient = std::make_unique<PluginClient>(client);
            PluginServiceOptions service;
            service.removedCallback = [components](const node_execution::PluginRemoved& removed) {
                components->pluginClient->RemoveChannel({removed.instance.instanceId, removed.instance.rpcEndpoint});
            };
            service.pluginsChangedCallback = [components] { components->Notify(); };
            service.stoppingCallback = [components] { components->pluginClient->ClearChannels(); };
            current.pluginService = std::make_unique<PluginService>(
                service, *current.plugins,
                [components](
                    node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
                    node_execution::TimePoint deadline, execution_contract::ExecutionDone done
                ) {
                    components->pluginClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            );
            current.tasks = std::make_unique<NodeExecutionService>(
                NodeExecutionOptions{
                    options.maxLiveSessions, options.taskLimits.maxComputeInvocations,
                    options.taskLimits.maxTaskRecords, options.shutdownTimeout
                },
                *current.pluginService
            );
            current.registrationRpc = std::make_unique<PluginRegistrationRpc>(
                *current.pluginService,
                [components](const std::string& endpoint) { return components->pluginClient->Probe(endpoint); }
            );
            current.registrationRpc->SetAllowedEndpointHosts(options.allowedPluginEndpointHosts);
            current.executionRpc =
                std::make_unique<NodeExecutionRpc>(*current.tasks, current.instanceId, options.maxInputBytes);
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
                [client = current.dataClient, instanceId = current.instanceId](
                    const data::DataReference& reference, JobTimePoint deadline, std::function<bool()> stop
                ) { return client->Acquire(reference, instanceId, deadline, std::move(stop)); }
            );
            current.nodeClient = std::make_unique<NodeExecutionClient>(
                NodeExecutionClientOptions{options.nodeRpc.connectTimeoutMs, options.nodeRpc.rpcTimeoutMs}
            );
            current.nodeProbe = std::make_unique<NodeProbeClient>(NodeProbeClientOptions{
                options.nodeRpc.connectTimeoutMs, static_cast<int>(options.nodeRpc.probeTimeout.count())
            });
            auto nodes = options.nodes;
            nodes.sessionRemovedCallback = [components](const NodeSessionIdentity& session) {
                components->nodeClient->RemoveChannel({session.endpoint, session.instanceId});
            };
            nodes.directoryChangedCallback = [components] {
                if (components->nodeProjection) {
                    components->nodeProjection->Changed();
                }
            };
            current.nodes = std::make_unique<NodeService>(nodes);
            current.nodeProjection = std::make_unique<NodeProjection>(
                [components] { return components->nodes->CaptureSnapshot(); }, *current.projection
            );
            current.nodeProjection->Start();
            TaskExecutionPort execution;
            const auto endpoint = options.rpcEndpoint;
            execution.execute = [components, endpoint](
                                    NodeDispatchTarget target, execution_contract::BoundExecution invocation,
                                    JobTimePoint deadline, execution_contract::ExecutionDone done
                                ) {
                if (components->tasks && target.endpoint == endpoint &&
                    target.nodeInstanceId == components->instanceId) {
                    ++components->localDispatches;
                    invocation.binding.pluginInstanceId = target.pluginInstanceId;
                    components->tasks->ExecuteAsync(std::move(invocation), deadline, std::move(done));
                } else {
                    components->nodeClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            };
            current.coordinator = std::make_unique<TaskCoordinator>(
                current.instanceId, *current.nodes, execution, options.taskDependencies, options.taskLimits,
                current.dataStore.get()
            );
            current.coordinator->ConfigureLifecycle([components, endpoint](
                                                        const NodeDispatchTarget& target, const std::string& taskId,
                                                        execution_contract::ExecutionCode reason
                                                    ) {
                if (components->tasks && target.endpoint == endpoint &&
                    target.nodeInstanceId == components->instanceId) {
                    return components->tasks->CancelExecution(taskId, reason);
                }
                return ExecutionControlClient(target.endpoint, ExecutionControlDestination::kNode)
                    .Cancel(taskId, reason, target.nodeInstanceId);
            });
            current.dispatcher = std::make_unique<JobService>(*current.jobs, *current.coordinator, options.dispatch);
            HttpGatewayQueries queries;
            queries.tasks = [components] { return components->coordinator->Snapshot(); };
            queries.results = [components] { return components->results->Snapshot(); };
            queries.data = [components] {
                const auto stored = components->dataStore->Snapshot();
                const auto served = components->dataRpc->Snapshot();
                const auto fetched = components->dataClient->Snapshot();
                return PlatformDataStatistics{stored.storage.usedBytes, stored.objects,         stored.leases,
                                              fetched.activeTransfers,  served.serverTransfers, fetched.bytesRead,
                                              served.bytesServed};
            };
            queries.projectionAvailable = [components] { return components->nodeProjection->IsAvailable(); };
            queries.projectionConverged = [components] { return components->nodeProjection->IsConverged(); };
            current.gateway = std::make_unique<HttpGateway>(*current.nodes, *current.dispatcher, std::move(queries));
            current.http = std::make_unique<HttpServer>(options.http);
            current.http->SetReady(false);
            current.gateway->RegisterRoutes(*current.http);
            current.controlRpc = std::make_unique<NodeControlRpc>(
                *current.nodes,
                [components, endpoint](const std::string& target) {
                    if (components->tasks && target == endpoint) {
                        return NodeProbeResult{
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
                current.childProxy = std::make_unique<TaskInvocationClient>(
                    options.controlEndpoint, BindTaskControlRpc(), current.instanceId, options.nodeRpc.rpcTimeoutMs
                );
            }
            std::function<std::string()> controlIdentity;
            execution_contract::TaskExecutionAuthorizer authorize;
            NodeExecutionService::ExecutionReportPort report;
            execution_contract::ChildInvokePort invoke;
            std::function<bool(const std::string&, const std::string&)> cancelChild;
            if (current.coordinator) {
                auto* coordinator = current.coordinator.get();
                controlIdentity = [instanceId = current.instanceId] { return instanceId; };
                authorize = [coordinator](execution_contract::ExecutionAuthorization& invocation) {
                    return coordinator->AuthorizeExecution(invocation);
                };
                report = [coordinator](const execution_contract::ExecutionState& state, const std::string&) {
                    return coordinator->ReportExecutionState(state);
                };
                invoke = [coordinator](
                             execution_contract::ChildInvocation invocation, TaskTimePoint deadline,
                             execution_contract::ExecutionDone done
                         ) { coordinator->InvokeChild(std::move(invocation), deadline, std::move(done)); };
                cancelChild = [coordinator](const std::string& taskId, const std::string& requestId) {
                    return coordinator->CancelChild(taskId, requestId);
                };
            } else {
                auto* session = current.nodeSession.get();
                auto* proxy = current.childProxy.get();
                controlIdentity = [session] { return session->ControlInstanceId(); };
                authorize = [proxy](execution_contract::ExecutionAuthorization& invocation) {
                    return proxy->AuthorizeExecution(invocation, invocation.binding.controlInstanceId);
                };
                report = [proxy](const execution_contract::ExecutionState& state, const std::string& controlId) {
                    return proxy->Report(state, controlId);
                };
                invoke = [proxy](
                             execution_contract::ChildInvocation invocation, TaskTimePoint deadline,
                             execution_contract::ExecutionDone done
                         ) {
                    const auto controlId = invocation.expectedControlInstanceId;
                    proxy->InvokeAsync(std::move(invocation), deadline, std::move(done), controlId);
                };
                cancelChild = [proxy,
                               tasks = current.tasks.get()](const std::string& taskId, const std::string& requestId) {
                    execution_contract::ChildInvocation caller;
                    caller.callerTaskId = taskId;
                    if (tasks->PrepareChild(caller)) {
                        return false;
                    }
                    return proxy->CancelChild(
                        taskId, requestId, caller.expectedControlInstanceId, caller.callerPluginInstanceId
                    );
                };
            }
            current.tasks->ConfigureTasks(current.instanceId, std::move(controlIdentity), std::move(authorize));
            current.tasks->ConfigureLifecycle(
                [](const node_execution::RuntimeToken& token, const std::string& taskId) {
                    return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                        .Query(taskId, token.instanceId);
                },
                [](const node_execution::RuntimeToken& token, const std::string& taskId,
                   execution_contract::ExecutionCode reason) {
                    return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                        .Cancel(taskId, reason, token.instanceId);
                },
                std::move(report)
            );
            current.childRpc = std::make_unique<PluginInvocationRpc>(
                *current.tasks, current.instanceId, std::move(invoke), options.maxInputBytes, std::move(cancelChild)
            );
            if (current.rpc->AddService(current.childRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 本机子调用服务注册失败");
            }
        }
        data::DataResolverPort resolve;
        if (current.nodes) {
            resolve = [nodes = current.nodes.get()](const data::DataReference& reference) {
                return nodes->ResolveDataProducer(reference.nodeInstanceId, reference.producerInstanceId);
            };
        } else {
            resolve = [session = current.nodeSession.get(),
                       control = options.controlEndpoint](const data::DataReference& reference
                      ) -> std::optional<std::string> {
                auto resolved = data::DataClient::ResolveProducer(
                    control, session->ControlInstanceId(), reference,
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(500)
                );
                if (auto* endpoint = std::get_if<std::string>(&resolved)) {
                    return std::move(*endpoint);
                }
                return std::nullopt;
            };
        }
        current.dataResolver =
            std::make_unique<data::DataResolverRpc>(current.instanceId, std::move(resolve), options.rpcEndpoint);
        if (current.rpc->AddService(current.dataResolver.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            throw std::runtime_error("Platform数据登记解析服务注册失败");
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
                [&current](const NodeSessionIdentity& identity, std::uint32_t capacity) -> std::optional<std::string> {
                if (!current.nodes->RegisterNode(identity.endpoint, identity.instanceId, capacity).accepted) {
                    return std::nullopt;
                }
                return current.instanceId;
            };
            ports.heartbeat = [&current](const NodeSessionIdentity& identity) {
                return current.nodes->TouchNode(identity);
            };
            ports.report = [&current](const NodePluginReport& report) {
                return current.nodes->ApplyReleaseReport(report).accepted;
            };
            current.nodeSession = std::make_unique<NodeSession>(std::move(session), std::move(ports));
            current.reportTarget.store(current.nodeSession.get(), std::memory_order_release);
            if (!current.nodeSession->Start([service = current.pluginService.get()] {
                    return service->InstanceAdvertisements();
                })) {
                throw std::runtime_error("Platform本地节点会话启动失败");
            }
        } else if (options.role == PlatformRole::kExecution) {
            if (!current.nodeSession->Start([service = current.pluginService.get()] {
                    return service->InstanceAdvertisements();
                })) {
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
            current.childProxy->CloseInvocations();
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
        if (current.childProxy) {
            current.childProxy->Close();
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
        if (current.nodeSession) {
            current.nodeSession->Stop();
        }
        current.reportTarget.store(nullptr, std::memory_order_release);
        if (current.pluginService) {
            current.pluginService->Stop();
        }
        if (current.nodes) {
            current.nodes->Stop();
        }
        if (current.nodeProjection) {
            current.nodeProjection->Stop();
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

TaskInvocationClient& PlatformApp::ChildProxy()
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
    if (!Impl::Drain(*components)) {
        components->admissionsClosed = true;
        m_impl->components = std::move(components);
        ++m_impl->generation;
        error += "；启动回滚未排空，保留本次资源并拒绝重启，请在实际执行退出后重试 Stop";
    }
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
    return current && current->nodes && current->nodes->HasNode(endpoint);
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
