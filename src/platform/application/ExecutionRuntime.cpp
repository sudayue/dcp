#include "ExecutionRuntime.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>

#include "execution/ExecutionControlClient.h"
#include "task/TaskControlRpcBinding.h"

namespace dcp {
namespace {
NodeControlClientOptions MakeRemoteOptions(const PlatformOptions& options)
{
    auto client = options.nodeControlRpc;
    client.controlEndpoint = options.controlEndpoint;
    return client;
}
}  // namespace

/** @brief 远端控制绑定完整拥有通信目标与两种客户端，缺失表示使用本地控制端口。 */
struct ExecutionRuntime::RemoteControl
{
    RemoteControl(const PlatformOptions& options, const std::string& instanceId)
        : endpoint(options.controlEndpoint)
        , nodes(MakeRemoteOptions(options))
        , tasks(options.controlEndpoint, BindTaskControlRpc(), instanceId, options.nodeRpc.rpcTimeout)
    {
    }
    const std::string endpoint;
    NodeControlClient nodes;
    TaskInvocationClient tasks;
};

ExecutionRuntime::ExecutionRuntime(const PlatformOptions& options, const std::string& instanceId)
    : m_instanceId(instanceId)
    , m_sessionOptions{
          {options.rpcEndpoint, instanceId}, static_cast<std::uint32_t>(options.maxLiveSessions),
          options.registration.heartbeatInterval
      }
    , m_maxInputSize(options.maxInputSize)
    , m_plugins(PluginDirectoryOptions{options.pluginHeartbeatTimeout, {}, options.maxInputSize})
    , m_pluginService(MakeServiceOptions(), m_plugins)
    , m_tasks(
          NodeExecutionOptions{
              options.maxLiveSessions, options.taskLimits.maxTaskRecords,
              options.shutdownTimeout
          },
          m_pluginService
      )
    , m_registrationRpc(m_pluginService)
    , m_publication(m_tasks)
    , m_executionRpc(m_tasks, m_publication, instanceId, options.maxInputSize)
{
    m_registrationRpc.SetAllowedEndpointHosts(options.allowedPluginEndpointHosts);
}

ExecutionRuntime::~ExecutionRuntime() = default;

PluginServiceOptions ExecutionRuntime::MakeServiceOptions()
{
    PluginServiceOptions service;
    service.removedCallback = [this](const node_execution::PluginRemoved& removed) {
        m_controlChannels.Retire(removed.instance.rpcEndpoint, removed.instance.instanceId);
    };
    // 服务在控制绑定完成后才启动；会话地址固定，并持续到插件服务及其通知尾部结束。
    service.pluginsChangedCallback = [this] {
        m_nodeSession->NotifyPluginsChanged();
        if (m_projectionChanged) {
            m_projectionChanged();
        }
    };
    return service;
}

void ExecutionRuntime::BindControl(ExecutionControlPorts ports)
{
    if (m_nodeSession) {
        throw std::logic_error("执行能力不能重复绑定控制端");
    }
    m_nodeSession = std::make_unique<NodeSession>(m_sessionOptions, std::move(ports.registration));
    ConfigureControl(std::move(ports));
}

void ExecutionRuntime::BindRemoteControl(const PlatformOptions& options)
{
    if (m_nodeSession) {
        throw std::logic_error("执行能力不能重复绑定控制端");
    }
    m_remoteControl = std::make_unique<RemoteControl>(options, m_instanceId);
    m_nodeSession = std::make_unique<NodeSession>(m_sessionOptions, m_remoteControl->nodes.Ports());
    auto* session = m_nodeSession.get();
    auto* proxy = &m_remoteControl->tasks;
    ExecutionControlPorts ports;
    ports.controlIdentity = [session] { return session->ControlInstanceId(); };
    ports.authorize = [proxy](
                          const execution_contract::ExecutionAssignment& invocation,
                          std::chrono::steady_clock::time_point& deadline
                      ) { return proxy->ConfirmTaskBinding(invocation, deadline); };
    ports.report = [proxy](const execution_contract::ExecutionState& state, const std::string& controlId) {
        return proxy->Report(state, controlId);
    };
    ports.prepareChildStream = [proxy](TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        TaskRelay::Dispatch dispatch;
        dispatch.contract = child;
        // 代理只转发，完整交付的权威任务由控制端维护。
        dispatch.callbacks.complete = [](TaskReport) {};
        dispatch.open = [proxy, child = std::move(child)](TaskRelay::Session& relay) {
            return proxy->OpenChildStream(child, relay);
        };
        return dispatch;
    };
    ports.cancelChild = [proxy, tasks = &m_tasks](const std::string& taskId, const std::string& requestId) {
        auto caller = tasks->ResolveCaller(taskId);
        const auto* binding = std::get_if<execution_contract::ExecutionBinding>(&caller);
        if (!binding) {
            return false;
        }
        return proxy->CancelChild(taskId, requestId, binding->controlInstanceId, binding->pluginInstanceId);
    };
    ConfigureControl(std::move(ports));
}

void ExecutionRuntime::ConfigureControl(ExecutionControlPorts ports)
{
    m_tasks.ConfigureTasks(m_instanceId, std::move(ports.controlIdentity), std::move(ports.authorize));
    m_tasks.ConfigureLifecycle(
        [this](const node_execution::RuntimeToken& token, const std::string& taskId) {
            auto client = m_controlChannels.Acquire(token.rpcEndpoint, token.instanceId, [this, &token] {
                return m_plugins.Contains(token);
            });
            return client->Query(taskId, token.instanceId);
        },
        [this](
            const node_execution::RuntimeToken& token, const std::string& taskId,
            execution_contract::ExecutionCode reason
        ) {
            auto client = m_controlChannels.Acquire(token.rpcEndpoint, token.instanceId, [this, &token] {
                return m_plugins.Contains(token);
            });
            return client->Cancel(taskId, reason, token.instanceId);
        },
        std::move(ports.report)
    );
    m_childRpc = std::make_unique<PluginInvocationRpc>(
        m_tasks, m_instanceId, m_maxInputSize, std::move(ports.cancelChild), std::move(ports.prepareChildStream)
    );
}

TaskRpcHandlers ExecutionRuntime::SharedTaskHandlers() noexcept
{
    return {*m_childRpc, *m_childRpc};
}

void ExecutionRuntime::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (!m_childRpc) {
        throw std::logic_error("执行能力必须先完成控制绑定");
    }
    if (server.AddService(&m_registrationRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
        !m_executionRpc.RegisterServices(server)) {
        throw std::runtime_error("Platform 执行服务注册失败");
    }
    if (!m_childRpc->RegisterServices(server, registerSharedTaskServices)) {
        throw std::runtime_error("Platform 本机子调用服务注册失败");
    }
}

void ExecutionRuntime::StartPlugins()
{
    if (!m_pluginService.Start()) {
        throw std::runtime_error("Platform 插件目录启动失败");
    }
}

void ExecutionRuntime::StartTasks()
{
    if (!m_tasks.Start()) {
        throw std::runtime_error("Platform 执行能力启动失败");
    }
}

void ExecutionRuntime::SetReady()
{
    m_publication.SetReady(true);
}

void ExecutionRuntime::StartSession()
{
    if (!m_nodeSession->Start([service = &m_pluginService] { return service->InstanceAdvertisements(); })) {
        throw std::runtime_error("Platform 节点会话登记失败");
    }
}

void ExecutionRuntime::ConfirmPluginExit(std::string_view instanceId)
{
    if (const auto plugin = m_plugins.Find(instanceId)) {
        m_pluginService.Remove(
            {plugin->rpcEndpoint, plugin->instanceId, plugin->registrationSessionId},
            node_execution::PluginRemovalReason::kProcessExited
        );
    }
    m_tasks.ConfirmPluginExit(instanceId);
}

void ExecutionRuntime::CloseAdmissions()
{
    m_executionRpc.CloseStreams();
    if (m_childRpc) {
        m_childRpc->CloseStreams();
    }
    m_publication.SetReady(false);
    m_tasks.Close();
}

void ExecutionRuntime::CloseInvocations()
{
    if (m_remoteControl) {
        m_remoteControl->tasks.CloseInvocations();
    }
}

bool ExecutionRuntime::DrainTasks(node_execution::TimePoint deadline)
{
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - node_execution::TimePoint::clock::now(), node_execution::TimePoint::duration::zero())
    );
    const bool streamsDrained = m_executionRpc.WaitStreamsDrained(remaining);
    const auto childRemaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - node_execution::TimePoint::clock::now(), node_execution::TimePoint::duration::zero())
    );
    const bool childrenDrained = !m_childRpc || m_childRpc->WaitStreamsDrained(childRemaining);
    return m_tasks.StopUntil(deadline) && streamsDrained && childrenDrained;
}

bool ExecutionRuntime::DrainControlProxy(node_execution::TimePoint deadline)
{
    if (!m_remoteControl) {
        return true;
    }
    m_remoteControl->tasks.Close();
    const auto remaining =
        std::max(deadline - std::chrono::steady_clock::now(), node_execution::TimePoint::duration::zero());
    return m_remoteControl->tasks.WaitDrained(std::chrono::duration_cast<std::chrono::milliseconds>(remaining));
}

void ExecutionRuntime::StopServices()
{
    if (m_nodeSession) {
        m_nodeSession->Stop();
    }
    m_pluginService.Stop();
}

LocalExecutionPorts ExecutionRuntime::MakeLocalPorts()
{
    LocalExecutionPorts ports;
    ports.identity = m_sessionOptions.session;
    ports.capacity = static_cast<std::uint32_t>(m_tasks.MaxTaskCount());
    ports.tasks.execute =
        [publication = &m_publication](
            BoundExecution execution, TaskStream& streams, TaskPayloadReceiverFactory receive, TaskDone done
        ) { publication->ExecuteLocal(std::move(execution), streams, std::move(receive), std::move(done)); };
    ports.tasks.relay = [publication = &m_publication](
                            execution_contract::ExecutionAssignment assignment, TaskRelay::Session& relay,
                            TaskStreamContract contract
                        ) { return publication->ExecuteRelay(std::move(assignment), relay, contract); };
    ports.tasks.cancel = [tasks = &m_tasks](const std::string& taskId, execution_contract::ExecutionCode reason) {
        return tasks->CancelExecution(taskId, reason);
    };
    ports.deliverySnapshot = [tasks = &m_tasks] { return tasks->CaptureDeliverySnapshot(); };
    return ports;
}

NodeExecutionService& ExecutionRuntime::Tasks() noexcept
{
    return m_tasks;
}

std::size_t ExecutionRuntime::PluginChannelCount() const
{
    return m_controlChannels.ChannelCount();
}

std::vector<execution_contract::ExecutionState> ExecutionRuntime::ExecutionStates() const
{
    return m_tasks.ExecutionStates();
}

TaskInvocationClient& ExecutionRuntime::ChildProxy()
{
    if (!m_remoteControl) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return m_remoteControl->tasks;
}
NodeSnapshot ExecutionRuntime::CaptureSnapshot()
{
    NodeSnapshot snapshot;
    snapshot.session = m_sessionOptions.session;
    snapshot.sequence = 1;
    snapshot.instanceSnapshot = m_pluginService.InstanceAdvertisements();
    snapshot.online = true;
    return snapshot;
}
void ExecutionRuntime::ConfigureProjection(std::function<void()> changed)
{
    m_projectionChanged = std::move(changed);
}
}  // namespace dcp
