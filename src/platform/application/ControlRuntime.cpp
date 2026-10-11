#include "ControlRuntime.h"

#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <unistd.h>

#include "execution/ExecutionControlClient.h"

namespace dcp {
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
    const PlatformOptions& options, const std::string& instanceId, data::ProducerDataStore& dataStore,
    std::shared_ptr<data::DataClient> dataClient, HttpGatewayQueries queries, NodeExecutionService* localExecution
)
    : m_instanceId(instanceId)
    , m_endpoint(options.rpcEndpoint)
    , m_localExecution(localExecution)
    , m_projection(OpenProjection(options.projection))
    , m_nodeClient(NodeExecutionClientOptions{options.nodeRpc.connectTimeoutMs, options.nodeRpc.rpcTimeoutMs})
    , m_nodeProbe(NodeProbeClientOptions{
          options.nodeRpc.connectTimeoutMs, static_cast<int>(options.nodeRpc.probeTimeout.count())
      })
    , m_nodes(MakeNodeOptions(options.nodes))
    , m_nodeProjection([nodes = &m_nodes] { return nodes->CaptureSnapshot(); }, *m_projection)
    , m_results(options.results)
    , m_jobs(
          options.jobs, m_results,
          [client = std::move(dataClient), instanceId](
              const data::DataReference& reference, JobTimePoint deadline, std::function<bool()> stop
          ) { return client->Acquire(reference, instanceId, deadline, std::move(stop)); }
      )
    , m_coordinator(instanceId, m_nodes, MakeExecutionPort(), options.taskDependencies, options.taskLimits, &dataStore)
    , m_dispatcher(m_jobs, m_coordinator, options.dispatch)
    , m_gateway(m_nodes, m_dispatcher, MakeQueries(std::move(queries)))
    , m_http(options.http)
    , m_controlRpc(m_nodes, MakeProbePort(), instanceId)
    , m_childControlRpc(m_coordinator, instanceId, options.maxInputBytes)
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
    return execution;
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
}

void ControlRuntime::DrainJobs()
{
    m_dispatcher.Stop();
}

bool ControlRuntime::WaitTasksDrained(TaskTimePoint deadline)
{
    return m_coordinator.WaitDrainedUntil(deadline);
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
    ports.cancelChild = [coordinator](const std::string& taskId, const std::string& requestId) {
        return coordinator->CancelChild(taskId, requestId);
    };
    return ports;
}

data::DataResolverPort ControlRuntime::DataResolver()
{
    return [nodes = &m_nodes](const data::DataReference& reference) {
        return nodes->ResolveDataProducer(reference.nodeInstanceId, reference.producerInstanceId);
    };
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
