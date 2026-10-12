#include "ControlRuntime.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <unistd.h>

#include "execution/ExecutionControlClient.h"

namespace dcp {
using execution_contract::ExecutionCode;
namespace {
std::unique_ptr<RuntimeDb> OpenProjection(const RuntimeDbOptions& options)
{
    auto database = std::make_unique<RuntimeDb>(options);
    if (database->Initialize(static_cast<int>(getpid())) == RuntimeDbInitResult::kOwnerConflict) {
        throw std::runtime_error("Platform 投影目录已有活跃 owner");
    }
    return database;
}
}  // namespace

ControlRuntime::ControlRuntime(
    const PlatformOptions& options, const std::string& instanceId, std::shared_ptr<payload::FileStore> files,
    HttpGatewayQueries queries, NodeExecutionService* localExecution, PluginClient* localClient
)
    : m_instanceId(instanceId)
    , m_endpoint(options.rpcEndpoint)
    , m_localExecution(localExecution)
    , m_localClient(localClient)
    , m_streams(TaskStreamOptions{std::move(files), options.maxLiveSessions, 4, options.maxTemporaryDataBytes})
    , m_projection(OpenProjection(options.projection))
    , m_nodeClient(NodeExecutionClientOptions{options.nodeRpc.connectTimeoutMs, options.nodeRpc.rpcTimeoutMs})
    , m_nodeProbe(NodeProbeClientOptions{
          options.nodeRpc.connectTimeoutMs, static_cast<int>(options.nodeRpc.probeTimeout.count())
      })
    , m_nodes(MakeNodeOptions(options.nodes))
    , m_nodeProjection([nodes = &m_nodes] { return nodes->CaptureSnapshot(); }, *m_projection)
    , m_results(options.results)
    , m_jobs(options.jobs, m_results)
    , m_coordinator(instanceId, m_nodes, MakeExecutionPort(), options.taskDependencies, options.taskLimits)
    , m_dispatcher(m_jobs, m_coordinator, options.dispatch)
    , m_gateway(m_nodes, m_dispatcher, MakeQueries(std::move(queries)))
    , m_http(options.http)
    , m_controlRpc(m_nodes, MakeProbePort(), instanceId)
    , m_childControlRpc(m_coordinator, instanceId, options.maxInputBytes, MakeChildDispatch())
{
    m_coordinator.ConfigureLifecycle(
        [this](const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason) {
            return CancelExecution(target, taskId, reason);
        }
    );
    m_http.SetReady(false);
    m_gateway.RegisterRoutes(m_http);
}

ControlRuntime::~ControlRuntime()
{
    // 节点扫描可通知投影，先结束通知源，再允许逆序析构投影及其快照借用。
    m_nodes.Stop();
    m_nodeProjection.Stop();
}

NodeServiceOptions ControlRuntime::MakeNodeOptions(NodeServiceOptions options)
{
    options.sessionRemovedCallback = [this, client = &m_nodeClient](const NodeSessionIdentity& session) {
        client->RemoveChannel({session.endpoint, session.instanceId});
        m_controlChannels.Retire(session.endpoint, session.instanceId);
    };
    // NodeService 构造不调用通知；完整控制能力建立后才启动扫描及登记入口。
    options.directoryChangedCallback = [this] { m_nodeProjection.Changed(); };
    return options;
}

bool ControlRuntime::MatchesLocalTarget(const NodeDispatchTarget& target) const
{
    return m_localExecution && target.endpoint == m_endpoint && target.nodeInstanceId == m_instanceId;
}

TaskExecutionPort ControlRuntime::MakeExecutionPort()
{
    TaskExecutionPort execution;
    execution.execute = [this](
                            NodeDispatchTarget target, execution_contract::BoundExecution invocation,
                            JobTimePoint deadline, execution_contract::ExecutionDone done
                        ) {
        if (MatchesLocalTarget(target)) {
            ++m_localDispatches;
            invocation.binding.pluginInstanceId = target.pluginInstanceId;
            m_localExecution->ExecuteAsync(std::move(invocation), deadline, std::move(done));
        } else {
            m_nodeClient.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    };
    execution.executeTask = [this](
                                NodeDispatchTarget target, execution_contract::BoundExecution invocation,
                                JobTimePoint deadline, TaskPayloadReceiverFactory receiveResult, TaskDone done
                            ) {
        execution_contract::ExecutionAuthorization metadata{
            execution_contract::MakePluginSelection(invocation),
            invocation.binding,
            invocation.request.requestId,
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
            invocation.request.input.ByteSize(),
            {}
        };
        auto schema = invocation.request.input.Schema();
        payload::Payload input(schema, std::move(invocation.request.input).TakeBytes());
        if (MatchesLocalTarget(target)) {
            ++m_localDispatches;
            auto prepared = m_localExecution->PrepareTask(metadata, deadline);
            if (auto* failure = std::get_if<TaskReport>(&prepared)) {
                done(
                    {std::get<execution_contract::ExecutionFailure>(std::move(failure->value)),
                     std::move(failure->message)}
                );
                return;
            }
            auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
            if (!m_localClient || !task->Begin()) {
                auto failure = TaskOutcome::Failed(
                    ExecutionCode::kUnavailable, "本地任务流端口不可用或已经派发",
                    execution_contract::ExecutionFact::kNotStarted
                );
                task->Complete({std::get<execution_contract::ExecutionFailure>(failure.value), failure.message});
                done(std::move(failure));
                return;
            }
            m_localClient->ExecuteTaskAsync(
                task->Target(), task->Metadata(), std::move(input), task->Deadline(), m_streams,
                std::move(receiveResult),
                [task, done = std::move(done)](TaskOutcome result) mutable {
                    if (const auto* success = std::get_if<TaskSuccess>(&result.value)) {
                        task->Complete(
                            {TaskDelivered{success->result.Schema(), success->result.ByteSize(), success->receipt},
                             result.message}
                        );
                    } else {
                        auto report = task->ClassifyFailure(
                            {std::get<execution_contract::ExecutionFailure>(result.value), result.message}
                        );
                        result.value = std::get<execution_contract::ExecutionFailure>(report.value);
                        result.message = report.message;
                        task->Complete(std::move(report));
                    }
                    done(std::move(result));
                }
            );
        } else {
            m_nodeClient.ExecuteTaskAsync(
                target, std::move(metadata), std::move(input), deadline, m_streams, std::move(receiveResult),
                std::move(done)
            );
        }
    };
    return execution;
}

TaskControlRpc::PrepareDispatch ControlRuntime::MakeChildDispatch()
{
    return [this](
               const NodeDispatchTarget& target, execution_contract::ExecutionAuthorization metadata,
               TaskTimePoint deadline
           ) -> std::variant<TaskControlRpc::Dispatch, TaskReport> {
        TaskControlRpc::Dispatch dispatch;
        if (MatchesLocalTarget(target)) {
            auto prepared = m_localExecution->PrepareTask(metadata, deadline);
            if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
                return std::move(*rejected);
            }
            auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
            dispatch.open = [this, task](TaskRelay::Session& relay, TaskStreamContext&) -> std::optional<TaskReport> {
                if (!m_localClient || !task->Begin()) {
                    return TaskReport{
                        execution_contract::ExecutionFailure{
                            ExecutionCode::kUnavailable,
                            {},
                            std::nullopt,
                            execution_contract::ExecutionFact::kNotStarted
                        },
                        "本地子任务流不可用或已经派发"
                    };
                }
                ++m_localDispatches;
                return m_localClient->OpenStream(task->Target(), task->Metadata(), task->Deadline(), relay);
            };
            dispatch.complete = [task](TaskReport report) { task->Complete(std::move(report)); };
            dispatch.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
        } else {
            dispatch.open = [this, target, metadata = std::move(metadata),
                             deadline](TaskRelay::Session& relay, TaskStreamContext&) {
                return m_nodeClient.OpenStream(target, metadata, deadline, relay);
            };
        }
        return dispatch;
    };
}

bool ControlRuntime::CancelExecution(
    const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason
)
{
    if (MatchesLocalTarget(target)) {
        return m_localExecution->CancelExecution(taskId, reason);
    }
    auto client = m_controlChannels.Acquire(target.endpoint, target.nodeInstanceId, [this, &target] {
        return m_nodes.IsCurrent({target.endpoint, target.nodeInstanceId});
    });
    return client->Cancel(taskId, reason, target.nodeInstanceId);
}

NodeProbeFunction ControlRuntime::MakeProbePort()
{
    return [probe = &m_nodeProbe, local = m_localExecution, endpoint = m_endpoint,
            instanceId = m_instanceId](const std::string& target) {
        if (local && target == endpoint) {
            return NodeProbeResult{true, instanceId, static_cast<std::uint32_t>(local->MaxTaskCount()), {}};
        }
        return probe->Probe(target);
    };
}

HttpGatewayQueries ControlRuntime::MakeQueries(HttpGatewayQueries queries)
{
    queries.tasks = [coordinator = &m_coordinator] { return coordinator->Snapshot(); };
    queries.results = [results = &m_results] { return results->Snapshot(); };
    queries.projectionAvailable = [projection = &m_nodeProjection] { return projection->IsAvailable(); };
    queries.projectionConverged = [projection = &m_nodeProjection] { return projection->IsConverged(); };
    return queries;
}

void ControlRuntime::RegisterServices(brpc::Server& server)
{
    if (server.AddService(&m_controlRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform 控制服务注册失败");
    }
    if (server.AddService(&m_childControlRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform 子调用控制服务注册失败");
    }
}

void ControlRuntime::Start()
{
    m_nodeProjection.Start();
    if (!m_nodes.Start() || !m_dispatcher.Start()) {
        throw std::runtime_error("Platform 控制能力启动失败");
    }
}

void ControlRuntime::StartHttp(int port)
{
    if (!m_http.Start(port)) {
        throw std::runtime_error("Platform HTTP 监听失败");
    }
}

void ControlRuntime::SetReady()
{
    m_http.SetReady(true);
    m_projection->SetReady(true);
}

void ControlRuntime::CloseAdmissions()
{
    m_projection->SetReady(false);
    m_http.SetReady(false);
    m_http.Stop();
    m_dispatcher.Close();
}

void ControlRuntime::CloseTasks()
{
    m_coordinator.Close();
    m_streams.Close();
    m_childControlRpc.CloseStreams();
}

void ControlRuntime::DrainJobs()
{
    m_dispatcher.Stop();
}

bool ControlRuntime::WaitTasksDrained(TaskTimePoint deadline)
{
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - TaskTimePoint::clock::now(), TaskTimePoint::duration::zero())
    );
    const bool streamsDrained = m_streams.WaitDrained(remaining);
    const auto childRemaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - TaskTimePoint::clock::now(), TaskTimePoint::duration::zero())
    );
    const bool childrenDrained = m_childControlRpc.WaitStreamsDrained(childRemaining);
    return m_coordinator.WaitDrainedUntil(deadline) && streamsDrained && childrenDrained;
}

void ControlRuntime::JoinHttp()
{
    m_http.Join();
}

void ControlRuntime::StopServices()
{
    m_nodes.Stop();
    m_nodeProjection.Stop();
    m_projection->Close();
}

ExecutionControlPorts ControlRuntime::ExecutionPorts()
{
    ExecutionControlPorts ports;
    auto* nodes = &m_nodes;
    ports.registration.registerNode = [nodes, instanceId = m_instanceId](
                                          const NodeSessionIdentity& identity, std::uint32_t capacity
                                      ) -> std::optional<std::string> {
        if (!nodes->RegisterNode(identity.endpoint, identity.instanceId, capacity).accepted) {
            return std::nullopt;
        }
        return instanceId;
    };
    ports.registration.heartbeat = [nodes](const NodeSessionIdentity& identity) { return nodes->TouchNode(identity); };
    ports.registration.report = [nodes](const NodePluginReport& report) {
        return nodes->ApplyReleaseReport(report).accepted;
    };
    auto* coordinator = &m_coordinator;
    ports.controlIdentity = [instanceId = m_instanceId] { return instanceId; };
    ports.authorize = [coordinator](execution_contract::ExecutionAuthorization& invocation) {
        return coordinator->AuthorizeExecution(invocation);
    };
    ports.report = [coordinator](const execution_contract::ExecutionState& state, const std::string&) {
        return coordinator->ReportExecutionState(state);
    };
    ports.invoke = [coordinator](
                       execution_contract::ChildInvocation invocation, TaskTimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) { coordinator->InvokeChild(std::move(invocation), deadline, std::move(done)); };
    ports.prepareChildStream = [rpc = &m_childControlRpc](
                                   execution_contract::ChildCallMetadata metadata, TaskStreamContext& context
                               ) { return rpc->PrepareChildStream(std::move(metadata), context); };
    ports.cancelChild = [coordinator](const std::string& taskId, const std::string& requestId) {
        return coordinator->CancelChild(taskId, requestId);
    };
    return ports;
}

bool ControlRuntime::IsNodeRegistered(const std::string& endpoint) const
{
    return m_nodes.HasNode(endpoint);
}

std::uint64_t ControlRuntime::LocalDispatchCount() const
{
    return m_localDispatches.load();
}
}  // namespace dcp
