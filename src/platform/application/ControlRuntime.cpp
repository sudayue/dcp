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
constexpr std::size_t kMaxConcurrentTransfers = 4;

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
    const PlatformOptions& options, const std::string& instanceId, std::shared_ptr<storage::FileStore> files,
    HttpGatewayQueries queries, ExecutionRuntime* localExecution
)
    : m_instanceId(instanceId)
    , m_endpoint(options.rpcEndpoint)
    , m_localExecution(localExecution)
    , m_streams(TaskStreamOptions{
          std::move(files), options.maxLiveSessions, kMaxConcurrentTransfers, options.maxPayloadCacheSize
      })
    , m_projection(OpenProjection(options.projection))
    , m_nodeClient(
          NodeExecutionClientOptions{options.nodeRpc.connectTimeout, options.nodeRpc.rpcTimeout},
          [this](const NodeSessionIdentity& session) { return m_nodes.IsCurrent(session); }
      )
    , m_nodeProbe(
          NodeProbeClientOptions{options.nodeRpc.connectTimeout, static_cast<int>(options.nodeRpc.probeTimeout.count())}
      )
    , m_nodes(MakeNodeOptions(options.nodes))
    , m_nodeProjection([nodes = &m_nodes] { return nodes->CaptureSnapshot(); }, *m_projection)
    , m_results(options.results)
    , m_jobs(options.jobs, m_results)
    , m_coordinator(instanceId, m_nodes, MakeExecutionPort(), options.taskLimits)
    , m_dispatcher(m_jobs, m_coordinator, options.dispatch)
    , m_gateway(
          m_nodes, m_dispatcher, MakeQueries(std::move(queries)), options.invocationTimeout, options.results.maxFileSize
      )
    , m_http(
          options.http,
          [gateway = &m_gateway](GatewayHttpRequest request) { return gateway->Handle(std::move(request)); }
      )
    , m_controlRpc(m_nodes, MakeProbePort(), instanceId)
    , m_childControlRpc(m_coordinator, instanceId, options.maxInputSize, MakeChildDispatch())
{
    m_coordinator.ConfigureLifecycle(
        [this](const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason) {
            return CancelExecution(target, taskId, reason);
        }
    );
    m_nodes.SetCapacityChanged([this] {
        m_coordinator.NotifyCapacityChanged();
        m_dispatcher.NotifyCapacityChanged();
    });
    m_http.SetReady(false);
}

ControlRuntime::~ControlRuntime()
{
    // 节点扫描可通知投影，先结束通知源，再允许逆序析构投影及其快照借用。
    m_nodes.Stop();
    m_nodes.SetCapacityChanged({});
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
    TaskExecutionPort execution = [this](
                                      NodeDispatchTarget target, BoundExecution invocation,
                                      TaskPayloadReceiverFactory receiveResult, TaskDone done
                                  ) {
        if (MatchesLocalTarget(target)) {
            ++m_localDispatches;
            m_localExecution->PublicationTransport().ExecuteLocal(
                std::move(invocation), m_streams, std::move(receiveResult), std::move(done)
            );
        } else {
            m_nodeClient.ExecuteTaskAsync(
                target, std::move(invocation), m_streams, std::move(receiveResult), std::move(done)
            );
        }
    };
    return execution;
}

TaskControlRpc::PrepareDispatch ControlRuntime::MakeChildDispatch()
{
    return [this](
               const NodeDispatchTarget& target, execution_contract::ExecutionAssignment metadata,
               TaskStreamContract contract
           ) -> std::variant<TaskControlRpc::Dispatch, TaskReport> {
        TaskControlRpc::Dispatch dispatch;
        dispatch.contract = contract;
        if (MatchesLocalTarget(target)) {
            dispatch.open = [this, metadata = std::move(metadata), contract](TaskRelay::Session& relay) {
                ++m_localDispatches;
                return m_localExecution->PublicationTransport().ExecuteRelay(metadata, relay, contract);
            };
        } else {
            dispatch.open = [this, target, metadata = std::move(metadata), contract](TaskRelay::Session& relay) {
                return m_nodeClient.OpenStream(target, metadata, relay, contract);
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
        return m_localExecution->Tasks().CancelExecution(taskId, reason);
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
            NodeProbeResult result;
            result.succeeded = true;
            result.instanceId = instanceId;
            result.capacity = static_cast<std::uint32_t>(local->Tasks().MaxTaskCount());
            result.computeCapacity = static_cast<std::uint32_t>(local->Tasks().MaxComputeTaskCount());
            return result;
        }
        return probe->Probe(target);
    };
}

HttpGatewayQueries ControlRuntime::MakeQueries(HttpGatewayQueries queries)
{
    queries.tasks = [coordinator = &m_coordinator] { return coordinator->Snapshot(); };
    queries.results = [results = &m_results] { return results->Snapshot(); };
    if (m_localExecution) {
        queries.delivery = [tasks = m_localExecution] { return tasks->Tasks().CaptureDeliverySnapshot(); };
    }
    queries.projectionAvailable = [projection = &m_nodeProjection] { return projection->IsAvailable(); };
    queries.projectionConverged = [projection = &m_nodeProjection] { return projection->IsConverged(); };
    return queries;
}

TaskControlRpc& ControlRuntime::TaskTransport() noexcept
{
    return m_childControlRpc;
}

void ControlRuntime::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(&m_controlRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform 控制服务注册失败");
    }
    if (!m_childControlRpc.RegisterServices(server, registerSharedTaskServices)) {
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
    ports.registration.registerNode = [nodes, local = m_localExecution, instanceId = m_instanceId](
                                          const NodeSessionIdentity& identity, std::uint32_t capacity
                                      ) -> std::optional<std::string> {
        if (!nodes
                 ->RegisterNode(
                     identity.endpoint, identity.instanceId, capacity,
                     static_cast<std::uint32_t>(local->Tasks().MaxComputeTaskCount())
                 )
                 .accepted) {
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
    ports.authorize = [coordinator](
                          const execution_contract::ExecutionAssignment& invocation, TaskTimePoint& deadline
                      ) { return coordinator->ConfirmTaskBinding(invocation, deadline); };
    ports.report = [coordinator](
                       const execution_contract::ExecutionState& state, const std::string& reporterInstanceId
                   ) { return coordinator->ReportExecutionState(state, reporterInstanceId); };
    ports.prepareChildStream = [rpc = &m_childControlRpc](TaskStreamChildRequest child) {
        return rpc->PrepareChildStream(std::move(child));
    };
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
