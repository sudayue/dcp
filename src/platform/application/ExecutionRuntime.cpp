#include "ExecutionRuntime.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>

#include "execution/ExecutionControlClient.h"
#include "node/TaskControlRpcBinding.h"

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
        , tasks(options.controlEndpoint, BindTaskControlRpc(), instanceId, options.nodeRpc.rpcTimeoutMs)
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
    , m_maxInputBytes(options.maxInputBytes)
    , m_plugins(PluginDirectoryOptions{options.pluginHeartbeatTimeout, {}, options.maxInputBytes})
    , m_pluginClient(MakeClientOptions(options))
    , m_pluginService(
          MakeServiceOptions(), m_plugins,
          [client = &m_pluginClient](
              node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
              node_execution::TimePoint deadline, execution_contract::ExecutionDone done
          ) { client->ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done)); }
      )
    , m_tasks(
          NodeExecutionOptions{
              options.maxLiveSessions, options.taskLimits.maxComputeInvocations, options.taskLimits.maxTaskRecords,
              options.shutdownTimeout
          },
          m_pluginService
      )
    , m_registrationRpc(
          m_pluginService, [client = &m_pluginClient](const std::string& endpoint) { return client->Probe(endpoint); }
      )
    , m_executionRpc(m_tasks, m_pluginClient, instanceId, options.maxInputBytes)
{
    m_registrationRpc.SetAllowedEndpointHosts(options.allowedPluginEndpointHosts);
}

ExecutionRuntime::~ExecutionRuntime() = default;

PluginClientOptions ExecutionRuntime::MakeClientOptions(const PlatformOptions& options)
{
    PluginClientOptions client;
    client.connectTimeoutMs = options.pluginRpc.connectTimeoutMs;
    client.rpcTimeoutMs = options.pluginRpc.rpcTimeoutMs;
    client.probeTimeout = options.pluginRpc.probeTimeout;
    client.isCurrent = [directory = &m_plugins](const node_execution::RuntimeToken& token) {
        return directory->Contains(token);
    };
    return client;
}

PluginServiceOptions ExecutionRuntime::MakeServiceOptions()
{
    PluginServiceOptions service;
    service.removedCallback = [this, client = &m_pluginClient](const node_execution::PluginRemoved& removed) {
        client->RemoveChannel({removed.instance.instanceId, removed.instance.rpcEndpoint});
        m_controlChannels.Retire(removed.instance.rpcEndpoint, removed.instance.instanceId);
    };
    // 服务在控制绑定完成后才启动；会话地址固定，并持续到插件服务及其通知尾部结束。
    service.pluginsChangedCallback = [this] { m_nodeSession->NotifyPluginsChanged(); };
    service.stoppingCallback = [client = &m_pluginClient] { client->ClearChannels(); };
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
    ports.authorize = [proxy](execution_contract::ExecutionAuthorization& invocation) {
        return proxy->AuthorizeExecution(invocation, invocation.binding.controlInstanceId);
    };
    ports.report = [proxy](const execution_contract::ExecutionState& state, const std::string& controlId) {
        return proxy->Report(state, controlId);
    };
    ports.invoke = [proxy](
                       execution_contract::ChildInvocation invocation, node_execution::TimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) {
        const auto controlId = invocation.expectedControlInstanceId;
        proxy->InvokeAsync(std::move(invocation), deadline, std::move(done), controlId);
    };
    ports.prepareChildStream = [proxy](execution_contract::ChildCallMetadata metadata, TaskStreamContext&)
        -> std::variant<TaskRelay::Dispatch, TaskReport> {
        TaskRelay::Dispatch dispatch;
        dispatch.open = [proxy, metadata = std::move(metadata)](TaskRelay::Session& relay, TaskStreamContext& context) {
            return proxy->OpenChildStream(metadata, metadata.expectedControlInstanceId, relay, context);
        };
        return dispatch;
    };
    ports.cancelChild = [proxy, tasks = &m_tasks](const std::string& taskId, const std::string& requestId) {
        execution_contract::ChildInvocation caller;
        caller.callerTaskId = taskId;
        if (tasks->PrepareChild(caller)) {
            return false;
        }
        return proxy->CancelChild(taskId, requestId, caller.expectedControlInstanceId, caller.callerPluginInstanceId);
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
        m_tasks, m_instanceId, std::move(ports.invoke), m_maxInputBytes, std::move(ports.cancelChild),
        std::move(ports.prepareChildStream)
    );
    m_controlBound = true;
}

void ExecutionRuntime::RequireBound() const
{
    if (!m_controlBound) {
        throw std::logic_error("执行能力尚未完成控制端绑定");
    }
}

void ExecutionRuntime::RegisterServices(brpc::Server& server)
{
    RequireBound();
    if (server.AddService(&m_registrationRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
        server.AddService(&m_executionRpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform 执行服务注册失败");
    }
    if (server.AddService(m_childRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform 本机子调用服务注册失败");
    }
}

void ExecutionRuntime::StartPlugins()
{
    RequireBound();
    if (!m_pluginService.Start()) {
        throw std::runtime_error("Platform 插件目录启动失败");
    }
}

void ExecutionRuntime::StartTasks()
{
    RequireBound();
    if (!m_tasks.Start()) {
        throw std::runtime_error("Platform 执行能力启动失败");
    }
}

void ExecutionRuntime::SetReady()
{
    m_executionRpc.SetReady(true);
}

void ExecutionRuntime::StartSession()
{
    RequireBound();
    if (!m_nodeSession->Start([service = &m_pluginService] { return service->InstanceAdvertisements(); })) {
        throw std::runtime_error("Platform 节点会话登记失败");
    }
}

void ExecutionRuntime::CloseAdmissions()
{
    m_executionRpc.CloseStreams();
    if (m_childRpc) {
        m_childRpc->CloseStreams();
    }
    m_executionRpc.SetReady(false);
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

PluginClient& ExecutionRuntime::PluginTransport() noexcept
{
    return m_pluginClient;
}

NodeExecutionService& ExecutionRuntime::Tasks() noexcept
{
    return m_tasks;
}

std::size_t ExecutionRuntime::PluginChannelCount() const
{
    return m_pluginClient.ChannelCount();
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
}  // namespace dcp
