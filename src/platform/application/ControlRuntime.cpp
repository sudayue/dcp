#include "ControlRuntime.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <unistd.h>

namespace dcp {
namespace {
constexpr std::size_t kMaxConcurrentTransfers = 4;

NodeServiceOptions MakeNodeOptions(const PlatformOptions& options)
{
    auto nodes = options.nodes;
    nodes.memoryBudget = options.memoryBudget;
    return nodes;
}

JobRegistryOptions MakeJobRegistryOptions(const PlatformOptions& options)
{
    auto jobs = options.jobs;
    jobs.memoryBudget = options.memoryBudget;
    return jobs;
}

JobServiceOptions MakeJobOptions(const PlatformOptions& options, const std::shared_ptr<storage::FileStore>& files)
{
    auto jobs = options.dispatch;
    jobs.memoryBudget = options.memoryBudget;
    jobs.executor.memoryBudget = options.memoryBudget;
    jobs.executor.payloadStore = files;
    // 输入预取为独立的有界流水线策略，与插件计算容量无关。
    jobs.executor.prefetchCount = 8;
    return jobs;
}
}  // namespace

ControlRuntime::ControlRuntime(
    const PlatformOptions& options, const std::string& instanceId, std::shared_ptr<storage::FileStore> files,
    HttpGatewayQueries queries, std::optional<LocalExecutionPorts> local
)
    : m_instanceId(instanceId)
    , m_local(std::move(local))
    , m_probe(
          NodeProbeClientOptions{options.nodeRpc.connectTimeout, static_cast<int>(options.nodeRpc.probeTimeout.count())}
      )
    , m_nodes(MakeNodeOptions(options))
    , m_publication(
          m_nodes,
          TaskPublicationOptions{
              {options.rpcEndpoint, instanceId},
              {files, options.maxLiveSessions, kMaxConcurrentTransfers, options.maxPayloadCacheSize,
               options.memoryBudget},
              {options.nodeRpc.connectTimeout, options.nodeRpc.rpcTimeout}
          },
          m_local ? m_local->tasks : LocalTaskExecutionPorts{}
      )
    , m_coordinator(
          instanceId, m_nodes,
          [publication = &m_publication](
              NodeDispatchTarget target, BoundExecution execution, TaskPayloadReceiverFactory receive, TaskDone done
          ) { publication->Execute(target, std::move(execution), std::move(receive), std::move(done)); },
          options.taskLimits
      )
    , m_jobs(MakeJobRegistryOptions(options))
    , m_dispatcher(m_jobs, m_coordinator, m_nodes, MakeJobOptions(options, files))
    , m_gateway(
          m_nodes, m_dispatcher, MakeQueries(std::move(queries), options.memoryBudget), options.invocationTimeout,
          options.memoryBudget
      )
    , m_http(
          options.http,
          [gateway = &m_gateway](GatewayHttpRequest request) { return gateway->Handle(std::move(request)); }
      )
    , m_controlRpc(
          m_nodes, MakeProbePort(), instanceId, [] { return std::chrono::steady_clock::now(); }, options.memoryBudget
      )
    , m_taskRpc(m_coordinator, m_publication, instanceId, options.maxInputSize)
{
    m_publication.BindCoordinator(m_coordinator);
    m_coordinator.ConfigureLifecycle([publication = &m_publication](
                                         const NodeDispatchTarget& target, const std::string& taskId,
                                         execution_contract::ExecutionCode reason
                                     ) { return publication->Cancel(target, taskId, reason); });
    m_nodes.ConfigureNotifications(
        [publication = &m_publication, reports = &m_controlRpc](const NodeSessionIdentity& session) {
            reports->DiscardReport(session);
            publication->RetireNode(session);
        },
        {}
    );
    m_nodes.SetCapacityChanged([tasks = &m_coordinator, jobs = &m_dispatcher] {
        tasks->NotifyCapacityChanged();
        jobs->NotifyCapacityChanged();
    });
    m_http.SetReady(false);
}
ControlRuntime::~ControlRuntime()
{
    StopServices();
}
NodeProbeFunction ControlRuntime::MakeProbePort()
{
    return [probe = &m_probe, local = m_local](const std::string& endpoint) {
        if (local && endpoint == local->identity.endpoint) {
            NodeProbeResult result;
            result.succeeded = true;
            result.instanceId = local->identity.instanceId;
            result.capacity = local->capacity;
            return result;
        }
        return probe->Probe(endpoint);
    };
}
HttpGatewayQueries ControlRuntime::MakeQueries(HttpGatewayQueries queries, std::shared_ptr<memory::MemoryBudget> budget)
{
    if (budget) {
        queries.memory = [budget = std::move(budget)] { return budget->Snapshot(); };
    }
    queries.tasks = [tasks = &m_coordinator] { return tasks->Snapshot(); };
    queries.results = [this] { return m_jobs.ResultSnapshot(); };
    if (m_local) {
        queries.delivery = m_local->deliverySnapshot;
    }
    return queries;
}
TaskRpcHandlers ControlRuntime::SharedTaskHandlers() noexcept
{
    return {m_taskRpc, m_taskRpc};
}
void ControlRuntime::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(&m_controlRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
        !m_taskRpc.RegisterServices(server, registerSharedTaskServices)) {
        throw std::runtime_error("Platform 控制服务注册失败");
    }
}
void ControlRuntime::Start()
{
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
}
void ControlRuntime::CloseAdmissions()
{
    m_http.SetReady(false);
    m_http.Stop();
    m_dispatcher.Close();
}
void ControlRuntime::CloseTasks()
{
    m_coordinator.Close();
    m_publication.Close();
    m_taskRpc.CloseStreams();
}
void ControlRuntime::DrainJobs()
{
    m_dispatcher.Stop();
}
bool ControlRuntime::WaitTasksDrained(TaskTimePoint deadline)
{
    const bool publicationDrained = m_publication.WaitDrainedUntil(deadline);
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - TaskTimePoint::clock::now(), TaskTimePoint::duration::zero())
    );
    const bool inboundDrained = m_taskRpc.WaitStreamsDrained(remaining);
    return m_coordinator.WaitDrainedUntil(deadline) && publicationDrained && inboundDrained;
}
void ControlRuntime::JoinHttp()
{
    m_http.Join();
}
void ControlRuntime::StopServices()
{
    m_nodes.Stop();
    m_nodes.SetCapacityChanged({});
    m_nodes.ConfigureNotifications({}, {});
}
ExecutionControlPorts ControlRuntime::MakeLocalExecutionPorts()
{
    if (!m_local) {
        throw std::logic_error("控制角色没有可绑定的本地执行能力");
    }
    ExecutionControlPorts ports;
    ports.registration.registerNode = [nodes = &m_nodes, instanceId = m_instanceId](
                                          const NodeSessionIdentity& identity, std::uint32_t capacity
                                      ) -> std::optional<std::string> {
        if (!nodes->RegisterNode(identity.endpoint, identity.instanceId, capacity).accepted) {
            return std::nullopt;
        }
        return instanceId;
    };
    ports.registration.heartbeat = [nodes = &m_nodes](const NodeSessionIdentity& identity) {
        return nodes->TouchNode(identity);
    };
    ports.registration.report = [nodes = &m_nodes](const NodePluginReport& report) {
        return nodes->ApplyReleaseReport(report).accepted;
    };
    ports.controlIdentity = [instanceId = m_instanceId] { return instanceId; };
    ports.authorize = [tasks = &m_coordinator](
                          const execution_contract::ExecutionAssignment& assignment, TaskTimePoint& deadline
                      ) { return tasks->ConfirmTaskBinding(assignment, deadline); };
    ports.report = [tasks = &m_coordinator](
                       const execution_contract::ExecutionState& state, const std::string& reporter
                   ) { return tasks->ReportExecutionState(state, reporter); };
    ports.prepareChildStream = [publication = &m_publication](TaskStreamChildRequest child) {
        return publication->PrepareChildStream(std::move(child));
    };
    ports.cancelChild = [tasks = &m_coordinator](const std::string& taskId, const std::string& requestId) {
        return tasks->CancelChild(taskId, requestId);
    };
    return ports;
}
bool ControlRuntime::IsNodeRegistered(const std::string& endpoint) const
{
    return m_nodes.HasNode(endpoint);
}
std::uint64_t ControlRuntime::LocalDispatchCount() const
{
    return m_publication.LocalDispatchCount();
}
std::vector<NodeSnapshot> ControlRuntime::CaptureSnapshot() const
{
    return m_nodes.CaptureSnapshot();
}
void ControlRuntime::ConfigureProjection(std::function<void()> changed)
{
    m_nodes.ConfigureNotifications(
        [publication = &m_publication, reports = &m_controlRpc](const NodeSessionIdentity& session) {
            reports->DiscardReport(session);
            publication->RetireNode(session);
        },
        std::move(changed)
    );
}
}  // namespace dcp
