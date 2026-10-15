#include "PluginHostGeneration.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <brpc/server.h>

#include "HostProcessExitGuard.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/storage/FileStore.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginTaskSubscription.h"
#include "plugins/framework/execution/WorkflowRuntime.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/framework/registration/RegistrationSession.h"
#include "transport/TaskInvocationClient.h"

namespace dcp::plugin {
namespace {

void ApplyLimit(const std::optional<std::size_t>& overrideValue, std::size_t& declared)
{
    if (overrideValue) {
        if (*overrideValue > declared) {
            throw std::invalid_argument("实例容量覆盖不得超过发布声明");
        }
        declared = *overrideValue;
    }
}

PluginCapacity ConfigureLimits(const PluginDefinition& descriptor, const PluginProcessOptions& options)
{
    if (const auto error = descriptor.Validate()) {
        throw std::invalid_argument(*error);
    }
    auto limits = descriptor.limits;
    ApplyLimit(options.maxRunning, limits.maxRunning);
    ApplyLimit(options.maxQueued, limits.maxQueued);
    ApplyLimit(options.maxQueuedSize, limits.maxQueuedSize);
    ApplyLimit(options.maxInputSize, limits.maxInputSize);
    ApplyLimit(options.maxResultSize, limits.maxResultSize);
    return limits;
}

}  // namespace

PluginHostGeneration::PluginHostGeneration(
    const PluginProcessOptions& options, const PluginLoader& loader, std::shared_ptr<PluginShutdown> shutdown
)
    : m_options(options)
    , m_loader(loader)
    , m_shutdown(std::move(shutdown))
{
}
PluginHostGeneration::~PluginHostGeneration()
{
    if (m_communicationThread.joinable()) {
        if (m_communicationStop != CommunicationStop::kSucceeded) {
            HostProcessExitGuard::Fail();
        }
        m_communicationThread.join();
    }
}
bool PluginHostGeneration::Start(std::string& error)
{
    auto loaded = m_loader(error);
    if (!loaded || (!loaded->executor && !loaded->workflow)) {
        if (error.empty()) {
            error = "插件加载器未交付执行器";
        }
        return false;
    }
    auto& status = m_status;
    status.descriptor = std::move(loaded->descriptor);
    status.instanceId = GenerateUuidV4();
    status.instanceName = m_options.instanceName.empty() ? status.descriptor.release.pluginId : m_options.instanceName;
    const auto limits = ConfigureLimits(status.descriptor, m_options);
    const bool hasWorkflow = loaded->workflow != nullptr;
    if (limits.maxRunning > std::numeric_limits<std::size_t>::max() - limits.maxQueued) {
        throw std::invalid_argument("运行数与排队数之和超出实例支持范围");
    }
    status.policy.maxLiveSessions = hasWorkflow
                                        ? m_options.maxLiveSessions
                                        : std::min(m_options.maxLiveSessions, limits.maxRunning + limits.maxQueued);
    auto admission = std::make_shared<RuntimeAdmission>(status.policy.maxLiveSessions, m_options.maxRetainedInputSize);
    auto activity = std::make_shared<RuntimeActivity>(limits.maxRunning);
    storage::FileStoreOptions fileOptions;
    fileOptions.directory = m_options.payloadDirectory / status.instanceId;
    fileOptions.cleanupInactiveGenerations = true;
    fileOptions.maxTotalSize = m_options.maxPayloadCacheSize;
    fileOptions.maxFileSize = std::max(limits.maxInputSize, limits.maxResultSize);
    m_files = std::make_shared<storage::FileStore>(std::move(fileOptions));
    TaskStreamOptions streamOptions;
    streamOptions.files = m_files;
    // 同一流池覆盖入站任务及其同时在途的子调用窗口，字节账本和文件缓存仍只有一份。
    std::size_t streamsPerTask = 1;
    if (hasWorkflow) {
        if (m_options.maxCallWindow == std::numeric_limits<std::size_t>::max()) {
            throw std::invalid_argument("子调用窗口导致任务流容量越界");
        }
        streamsPerTask += m_options.maxCallWindow;
    }
    if (status.policy.maxLiveSessions > std::numeric_limits<std::size_t>::max() / streamsPerTask) {
        throw std::invalid_argument("逻辑任务及子调用的流容量越界");
    }
    streamOptions.maxSessions = status.policy.maxLiveSessions * streamsPerTask;
    streamOptions.maxOutgoingSize = m_options.maxPayloadCacheSize;
    m_streams = std::make_shared<TaskStream>(std::move(streamOptions));
    auto enabled = m_options.enabledOperations;
    if (enabled.empty()) {
        for (const auto& operation : status.descriptor.operations) {
            enabled.push_back(operation.name);
        }
    }
    std::map<std::string, PluginOperationCapability> capabilities;
    for (const auto& capability : m_options.operationCapabilities) {
        if (!FindPluginOperation(status.descriptor.operations, capability.operation) || capability.maxInputSize == 0 ||
            capability.maxResultSize == 0 || capability.maxInputSize > status.descriptor.limits.maxInputSize ||
            capability.maxResultSize > status.descriptor.limits.maxResultSize ||
            !capabilities.emplace(capability.operation, capability).second) {
            throw std::invalid_argument("操作资源合同未知、重复或超过完整发布总额");
        }
    }
    for (const auto& operation : enabled) {
        PluginOperationCapability capability{operation, limits.maxInputSize, limits.maxResultSize};
        const auto declared = capabilities.find(operation);
        if (declared != capabilities.end()) {
            capability.maxInputSize = std::min(capability.maxInputSize, declared->second.maxInputSize);
            capability.maxResultSize = std::min(capability.maxResultSize, declared->second.maxResultSize);
        }
        status.policy.enabledOperations.push_back(std::move(capability));
    }
    ComputeRuntimeOptions execution;
    execution.instanceId = status.instanceId;
    execution.maxRunning = limits.maxRunning;
    execution.maxQueued = limits.maxQueued;
    execution.maxQueuedSize = limits.maxQueuedSize;
    execution.maxPayloadSize = limits.maxInputSize;
    execution.maxResultSize = limits.maxResultSize;
    execution.allowedThreads = m_options.allowedThreads;
    execution.executionTimeout = m_options.executionTimeout;
    execution.shutdownTimeout = m_options.shutdownTimeout;
    execution.shutdown = m_shutdown;
    execution.activity = activity;
    execution.admission = admission;
    if (!m_options.platformEndpoint.empty()) {
        m_subtasks = std::make_shared<TaskInvocationClient>(
            m_options.platformEndpoint, plugin::BindPluginTaskRpc(), status.instanceId
        );
    }
    m_executions = std::make_shared<ExecutionTracker>();
    if (!m_options.platformEndpoint.empty()) {
        m_executions->SetExitReporter([client = m_subtasks](
                                          execution_contract::ExecutionState state, const std::string& nodeInstanceId
                                      ) { return client->Report(state, nodeInstanceId); });
    }
    std::unique_ptr<ComputeRuntime> compute;
    std::unique_ptr<WorkflowRuntime> workflowRuntime;
    if (loaded->executor) {
        compute = std::make_unique<ComputeRuntime>(std::move(loaded->executor), std::move(execution));
    }
    if (hasWorkflow) {
        if (m_options.platformEndpoint.empty()) {
            throw std::invalid_argument("Workflow 宿主必须配置本机 Platform endpoint");
        }
        WorkflowRuntimeOptions workflow;
        workflow.maxLiveSessions = status.policy.maxLiveSessions;
        workflow.admission = admission;
        workflow.maxInputSize = limits.maxInputSize;
        workflow.maxResultSize = limits.maxResultSize;
        workflow.maxRetainedInputSize = m_options.maxRetainedInputSize;
        workflow.maxCallInputSize = m_options.maxCallInputSize;
        workflow.maxCallWindow = m_options.maxCallWindow;
        workflow.shutdownTimeout = m_options.shutdownTimeout;
        workflow.shutdown = m_shutdown;
        workflow.files = m_files;
        workflow.invokeTask = [client = m_subtasks, streams = m_streams](
                                  execution_contract::ChildCallMetadata metadata, payload::Payload input,
                                  std::chrono::steady_clock::time_point deadline,
                                  TaskPayloadReceiverFactory receiveResult, TaskDone done
                              ) {
            const auto nodeInstanceId = metadata.expectedNodeInstanceId;
            return client->InvokeTaskAsync(
                std::move(metadata), std::move(input), deadline, *streams, std::move(receiveResult), std::move(done),
                nodeInstanceId
            );
        };
        workflowRuntime = std::make_unique<WorkflowRuntime>(
            std::move(loaded->workflow), WorkflowInvokePort{}, activity, std::move(workflow)
        );
    }
    execution_contract::TaskExecutionAuthorizer authorize;
    if (m_subtasks) {
        authorize = [client = m_subtasks](execution_contract::ExecutionAuthorization& invocation) {
            return client->ClaimExecution(invocation, invocation.binding.nodeInstanceId);
        };
    }
    PluginRuntimeOptions runtimeOptions;
    runtimeOptions.descriptor = status.descriptor;
    runtimeOptions.instanceId = status.instanceId;
    runtimeOptions.instanceName = status.instanceName;
    runtimeOptions.policy = status.policy;
    runtimeOptions.authorize = std::move(authorize);
    runtimeOptions.executions = m_executions;
    runtimeOptions.admission = admission;
    runtimeOptions.activity = activity;
    runtimeOptions.shutdown = m_shutdown;
    runtimeOptions.files = m_files;
    m_runtime =
        std::make_unique<PluginRuntime>(std::move(compute), std::move(workflowRuntime), std::move(runtimeOptions));
    // 只有 Runtime 已接管执行器才保留借用回调；此前装配失败由局部 RAII 回收未运行的资源。
    m_drainOwnedResources = std::move(loaded->drainOwnedResources);
    if (!m_options.platformEndpoint.empty()) {
        PluginTaskSubscriptionOptions subscription;
        subscription.platformEndpoint = m_options.platformEndpoint;
        subscription.pluginEndpoint = m_options.advertiseEndpoint;
        subscription.instanceId = status.instanceId;
        subscription.maxLiveSessions = status.policy.maxLiveSessions;
        subscription.rpcTimeout = m_options.registrationTimeout;
        subscription.retryBackoff = m_options.registrationRetryBackoff;
        subscription.shutdown = m_shutdown;
        subscription.registered = [this] { return m_registration && m_registration->IsRegistered(); };
        m_subscription = std::make_unique<PluginTaskSubscription>(*m_runtime, m_streams, std::move(subscription));
    }
    m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime);
    m_server = std::make_unique<brpc::Server>();
    if (m_server->AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        error = "向插件 Server 添加 v10 执行控制服务失败";
        return false;
    }
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    serverOptions.num_threads = static_cast<int>(m_options.rpcThreads);
    if (m_server->Start(m_options.listenEndpoint.c_str(), &serverOptions) != 0) {
        error = "插件监听启动失败：" + m_options.listenEndpoint;
        return false;
    }
    m_serverStarted = true;
    if (!m_options.platformEndpoint.empty()) {
        const PluginRegistrationClient client(
            {m_options.platformEndpoint, static_cast<int>(m_options.registrationTimeout.count())}
        );
        RegistrationTransport transport;
        const auto endpoint = m_options.advertiseEndpoint;
        transport.registerPlugin = [client, endpoint, status] {
            return client.RegisterPlugin(
                status.descriptor, endpoint, status.instanceId, status.instanceName, status.policy
            );
        };
        transport.heartbeat = [client, endpoint, instanceId = status.instanceId] {
            return client.PluginHeartbeat(endpoint, instanceId);
        };
        RegistrationSessionOptions registration;
        registration.heartbeatInterval = m_options.heartbeatInterval;
        registration.initialRetryBackoff = m_options.registrationRetryBackoff;
        m_registration = std::make_unique<RegistrationSession>(registration, std::move(transport));
        if (!m_registration->Start()) {
            error = "插件注册维护线程启动失败";
            return false;
        }
        if (!m_subscription->Start()) {
            error = "插件订阅维护线程启动失败";
            return false;
        }
    }
    return true;
}

bool PluginHostGeneration::WaitForReady(
    std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted
)
{
    const auto cancelled = [this, &interrupted] {
        return m_shutdown->Deadline() != std::chrono::steady_clock::time_point::max() || (interrupted && interrupted());
    };
    if (!m_serverStarted || cancelled() || std::chrono::steady_clock::now() >= deadline) {
        return false;
    }
    return !m_registration || m_registration->WaitUntilRegistered(deadline, cancelled);
}

bool PluginHostGeneration::Drain()
{
    if (m_subscription) {
        m_subscription->CloseFetch();
    }
    if (m_runtime) {
        m_runtime->RequestStop();
    }
    if (m_streams) {
        m_streams->Close();
    }
    if (m_subtasks) {
        m_subtasks->CloseInvocations();
    }
    // 所有等待共用首次停止的剩余预算；失败返回时整代仍由 App 拥有。
    const auto deadline = m_shutdown->Deadline();
    const auto remaining = [deadline] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero())
        );
    };
    bool clean = !m_streams || m_streams->WaitDrained(remaining());
    clean = (!m_runtime || m_runtime->WaitStopped()) && clean;
    clean = (!m_subscription || m_subscription->WaitDrained(remaining())) && clean;
    if (m_subtasks) {
        if (clean) {
            m_subtasks->Close();
        }
        clean = m_subtasks->WaitDrained(remaining()) && clean;
    }
    if (!clean) {
        return false;
    }
    if (!m_ownedResourcesDrained) {
        try {
            if (m_drainOwnedResources && !m_drainOwnedResources(deadline)) {
                return false;
            }
        } catch (...) {
            return false;
        }
        m_ownedResourcesDrained = true;
    }
    // 登记回调和 Server::Join 同样可能借用资源；独立收尾线程由整代拥有，超期不销毁它。
    std::unique_lock<std::mutex> lock(m_communicationMutex);
    if (m_communicationStop == CommunicationStop::kNotStarted) {
        m_communicationStop = CommunicationStop::kPending;
        try {
            m_communicationThread = std::thread([this] {
                bool succeeded = true;
                try {
                    if (m_registration) {
                        m_registration->Stop();
                    }
                    if (m_serverStarted) {
                        m_server->Stop(0);
                        m_server->Join();
                    }
                } catch (...) {
                    succeeded = false;
                }
                std::lock_guard<std::mutex> completedLock(m_communicationMutex);
                m_communicationStop = succeeded ? CommunicationStop::kSucceeded : CommunicationStop::kFailed;
                m_communicationCondition.notify_all();
            });
        } catch (...) {
            m_communicationStop = CommunicationStop::kFailed;
        }
    }
    if (!m_communicationCondition.wait_until(
            lock, deadline, [this] { return m_communicationStop != CommunicationStop::kPending; }
        ) ||
        m_communicationStop != CommunicationStop::kSucceeded) {
        return false;
    }
    lock.unlock();
    if (m_communicationThread.joinable()) {
        m_communicationThread.join();
    }
    m_serverStarted = false;
    return true;
}

const PluginHostStatus& PluginHostGeneration::Status() const noexcept
{
    return m_status;
}
}  // namespace dcp::plugin
