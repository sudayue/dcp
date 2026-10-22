#include "PluginHostGeneration.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include "HostProcessExitGuard.h"
#include "PluginInstanceSetup.h"
#include "PluginTaskEndpoint.h"
#include "infra/identity/Uuid.h"
#include "infra/process/ProcessIdentity.h"
#include "infra/storage/FileStore.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/framework/registration/RegistrationSession.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
PluginHostGeneration::PluginHostGeneration(
    PluginProcessOptions& options, const PluginCreator& creator, std::shared_ptr<PluginShutdown> shutdown
)
    : m_options(options)
    , m_creator(creator)
    , m_instanceId(GenerateUuidV4())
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
    m_plugin = m_creator(error);
    if (!m_plugin) {
        if (error.empty()) {
            error = "插件创建规则未交付实体";
        }
        return false;
    }
    auto configuration = PreparePluginInstance(*m_plugin, m_options, m_instanceId);
    if (!m_options.memoryBudget) {
        // App 拥有配置，Start/Drain 串行；跨代沿用同一进程预算及峰值，不重置仍保活的租约。
        m_options.memoryBudget = configuration.execution.memoryBudget;
    }
    // 从这一刻开始，初始化失败或抛出也由本代保存并排空部分资源。
    if (!m_plugin->InitializeResources(configuration.execution, error)) {
        if (error.empty()) {
            error = "插件资源初始化失败";
        }
        return false;
    }
    const auto& execution = configuration.execution;
    storage::FileStoreOptions fileOptions;
    fileOptions.directory = m_options.payloadDirectory / configuration.instanceId;
    fileOptions.cleanupInactiveGenerations = true;
    fileOptions.maxTotalSize = m_options.maxPayloadCacheSize;
    // 同一缓存还接管远端子操作结果，不能用父操作的输入/最终结果预算限制它。
    // 每次根/子结果接纳仍按所属操作及集合预算检查，共享缓存另受总额约束。
    fileOptions.maxFileSize = m_options.maxPayloadCacheSize;
    m_files = std::make_shared<storage::FileStore>(std::move(fileOptions));
    TaskStreamOptions streamOptions;
    streamOptions.files = m_files;
    streamOptions.memoryBudget = execution.memoryBudget;
    // 同一流池覆盖入站任务及其同时在途的子调用窗口，字节账本和文件缓存仍只有一份。
    // 最终配置已限定窗口为 1024、会话为 65536；支持平台的 size_t 可容纳该乘积。
    const std::size_t streamsPerTask = 1 + execution.maxCallWindow;
    streamOptions.maxSessions = execution.maxLiveSessions * streamsPerTask;
    streamOptions.maxOutgoingSize = m_options.maxPayloadCacheSize;
    m_streams = std::make_shared<TaskStream>(std::move(streamOptions));
    if (!m_options.platformEndpoint.empty()) {
        m_nodeClient = std::make_shared<TaskInvocationClient>(
            m_options.platformEndpoint, BindPluginTaskRpc(), configuration.instanceId
        );
    }
    PluginRuntimeOptions runtime;
    runtime.configuration = std::move(configuration);
    runtime.shutdown = m_shutdown;
    runtime.files = m_files;
    const auto unavailableActivity = [](const auto&) -> execution_contract::ExecutionActivityResult {
        return execution_contract::ExecutionActivityError{
            execution_contract::ExecutionFailure::Create(execution_contract::ExecutionCode::kUnavailable),
            "宿主未连接执行节点活动许可服务"
        };
    };
    runtime.acquireActivity = unavailableActivity;
    runtime.queryActivity = unavailableActivity;
    runtime.releaseActivity = unavailableActivity;
    if (m_nodeClient) {
        runtime.acquireActivity = [client = m_nodeClient](const auto& request) {
            return client->AcquireActivity(request);
        };
        runtime.queryActivity = [client = m_nodeClient](const auto& request) { return client->QueryActivity(request); };
        runtime.releaseActivity = [client = m_nodeClient](const auto& request) {
            return client->ReleaseActivity(request);
        };
        runtime.authorize = [client = m_nodeClient](
                                const execution_contract::ExecutionReference& reference, auto& deadline
                            ) { return client->ClaimExecution(reference, deadline); };
        runtime.reportExit = [client = m_nodeClient](
                                 const execution_contract::ExecutionState& state, const std::string& node
                             ) { return client->Report(state, node); };
        runtime.invokeTask = [client = m_nodeClient, streams = m_streams](
                                 TaskStreamChildRequest child, payload::Payload input,
                                 TaskPayloadReceiverFactory receiveResult, TaskDone done
                             ) {
            return client->InvokeTaskAsync(
                std::move(child), std::move(input), *streams, std::move(receiveResult), std::move(done)
            );
        };
    }
    m_runtime = std::make_unique<PluginRuntime>(m_plugin, std::move(runtime));
    m_endpoint = std::make_unique<PluginTaskEndpoint>(*m_runtime, m_streams, m_options, m_shutdown);
    if (!m_endpoint->Start(error)) {
        return false;
    }
    // 登记响应返回前即可派发；任务监听和结果确认必须先可用。
    if (m_nodeClient) {
        const auto& frozen = m_runtime->Configuration();
        PluginRegistrationClientOptions client;
        client.platformEndpoint = m_options.platformEndpoint;
        client.timeout = static_cast<int>(m_options.registrationTimeout.count());
        const auto process = process::ReadCurrentProcessIdentity();
        PluginInstanceAdvertisement instance;
        instance.processId = static_cast<std::uint32_t>(process.pid);
        instance.processStartTicks = process.startTicks;
        instance.instanceId = frozen.instanceId;
        instance.rpcEndpoint = m_options.advertiseEndpoint;
        instance.instanceName = frozen.instanceName;
        instance.advertisement = m_runtime->Advertisement();
        auto transport = PreparePluginRegistration(std::move(client), std::move(instance));
        RegistrationSessionOptions registration;
        registration.heartbeatInterval = m_options.heartbeatInterval;
        registration.initialRetryBackoff = m_options.registrationRetryBackoff;
        m_registration = std::make_unique<RegistrationSession>(registration, std::move(transport));
        if (!m_registration->Start()) {
            error = "插件注册维护线程启动失败";
            return false;
        }
    }
    return true;
}

bool PluginHostGeneration::Drain()
{
    if (m_endpoint) {
        m_endpoint->CloseAdmission();
    }
    if (m_runtime) {
        m_runtime->RequestStop();
    }
    if (m_streams) {
        m_streams->Close();
    }
    if (m_nodeClient) {
        m_nodeClient->CloseInvocations();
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
    if (clean && m_plugin && !m_pluginResourcesDrained) {
        try {
            m_pluginResourcesDrained = m_plugin->DrainResourcesUntil(deadline);
        } catch (...) {
            m_pluginResourcesDrained = false;
        }
        clean = m_pluginResourcesDrained;
    }
    clean = (!m_endpoint || m_endpoint->WaitDrained(remaining())) && clean;
    if (m_nodeClient) {
        if (clean) {
            m_nodeClient->Close();
        }
        clean = m_nodeClient->WaitDrained(remaining()) && clean;
    }
    if (!clean) {
        return false;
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
                    if (m_endpoint) {
                        m_endpoint->StopServer();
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
    return true;
}

PluginHostStatus PluginHostGeneration::Status() const
{
    const auto& configuration = m_runtime->Configuration();
    return {m_runtime->Advertisement(), configuration.instanceId, configuration.instanceName};
}
}  // namespace dcp::plugin
