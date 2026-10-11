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
#include "data/DataClient.h"
#include "data/DataProducerRpc.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "plugins/framework/execution/ChildCallGateway.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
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
    ApplyLimit(options.maxQueuedBytes, limits.maxQueuedBytes);
    ApplyLimit(options.maxInputBytes, limits.maxInputBytes);
    ApplyLimit(options.maxResultBytes, limits.maxResultBytes);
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
    auto admission = std::make_shared<RuntimeAdmission>(status.policy.maxLiveSessions, m_options.maxRetainedInputBytes);
    auto activity = std::make_shared<RuntimeActivity>(limits.maxRunning);
    data::ProducerDataOptions dataOptions;
    dataOptions.storage.directory = m_options.temporaryDataDirectory / status.instanceId;
    dataOptions.storage.maxTotalBytes = m_options.maxTemporaryDataBytes;
    dataOptions.storage.maxResultBytes = std::max(limits.maxInputBytes, limits.maxResultBytes);
    m_dataStore = std::make_shared<data::ProducerDataStore>(status.instanceId, std::move(dataOptions));
    if (!m_options.platformEndpoint.empty()) {
        m_dataClient = std::make_shared<data::DataClient>(m_options.platformEndpoint);
    }
    auto enabled = m_options.enabledOperations;
    if (enabled.empty()) {
        for (const auto& operation : status.descriptor.operations) {
            enabled.push_back(operation.name);
        }
    }
    std::map<std::string, PluginOperationCapability> capabilities;
    for (const auto& capability : m_options.operationCapabilities) {
        if (!FindPluginOperation(status.descriptor.operations, capability.operation) || capability.maxInputBytes == 0 ||
            capability.maxResultBytes == 0 || capability.maxInputBytes > status.descriptor.limits.maxInputBytes ||
            capability.maxResultBytes > status.descriptor.limits.maxResultBytes ||
            !capabilities.emplace(capability.operation, capability).second) {
            throw std::invalid_argument("操作资源合同未知、重复或超过完整发布总额");
        }
    }
    for (const auto& operation : enabled) {
        PluginOperationCapability capability{operation, limits.maxInputBytes, limits.maxResultBytes};
        const auto declared = capabilities.find(operation);
        if (declared != capabilities.end()) {
            capability.maxInputBytes = std::min(capability.maxInputBytes, declared->second.maxInputBytes);
            capability.maxResultBytes = std::min(capability.maxResultBytes, declared->second.maxResultBytes);
        }
        status.policy.enabledOperations.push_back(std::move(capability));
    }
    ComputeRuntimeOptions execution;
    execution.instanceId = status.instanceId;
    execution.maxRunning = limits.maxRunning;
    execution.maxQueued = limits.maxQueued;
    execution.maxQueuedBytes = limits.maxQueuedBytes;
    execution.maxPayloadBytes = limits.maxInputBytes;
    execution.maxResultBytes = limits.maxResultBytes;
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
    PluginDataReader readData;
    if (m_dataClient) {
        readData = [client = m_dataClient](
                       const data::DataReference& reference, const std::string& nodeId,
                       std::chrono::steady_clock::time_point deadline, std::function<bool()> stop
                   ) { return client->Acquire(reference, nodeId, deadline, std::move(stop)); };
    }
    if (hasWorkflow) {
        if (m_options.platformEndpoint.empty()) {
            throw std::invalid_argument("Workflow 宿主必须配置本机 Platform endpoint");
        }
        WorkflowRuntimeOptions workflow;
        workflow.maxLiveSessions = status.policy.maxLiveSessions;
        workflow.admission = admission;
        workflow.maxInputBytes = limits.maxInputBytes;
        workflow.maxResultBytes = limits.maxResultBytes;
        workflow.maxRetainedInputBytes = m_options.maxRetainedInputBytes;
        workflow.maxCallInputBytes = m_options.maxCallInputBytes;
        workflow.maxCallWindow = m_options.maxCallWindow;
        workflow.shutdownTimeout = m_options.shutdownTimeout;
        workflow.shutdown = m_shutdown;
        auto gateway = std::make_shared<ChildCallGateway>(
            [client =
                 m_subtasks](execution_contract::ChildInvocation invocation, execution_contract::ExecutionDone done) {
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs);
                const auto nodeInstanceId = invocation.expectedNodeInstanceId;
                return client->InvokeAsync(
                    std::move(invocation), deadline,
                    [done = std::move(done)](execution_contract::ExecutionOutcome outcome) {
                        done(std::move(outcome));
                    },
                    nodeInstanceId
                );
            },
            readData, m_dataStore, m_executions
        );
        workflow.materializeResult = [gateway](
                                         execution_contract::ExecutionOutcome outcome, const std::string& parent,
                                         std::chrono::steady_clock::time_point deadline
                                     ) { return gateway->MaterializeResult(std::move(outcome), parent, deadline); };
        workflowRuntime = std::make_unique<WorkflowRuntime>(
            std::move(loaded->workflow),
            [gateway](execution_contract::ChildInvocation invocation, execution_contract::ExecutionDone done) {
                return gateway->Invoke(std::move(invocation), std::move(done));
            },
            activity, std::move(workflow)
        );
    }
    execution_contract::TaskExecutionAuthorizer authorize;
    if (m_subtasks) {
        authorize = [client = m_subtasks](execution_contract::ExecutionAuthorization& invocation) {
            return client->AuthorizeExecution(invocation, invocation.binding.nodeInstanceId);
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
    runtimeOptions.dataStore = m_dataStore;
    runtimeOptions.readData = std::move(readData);
    m_runtime =
        std::make_unique<PluginRuntime>(std::move(compute), std::move(workflowRuntime), std::move(runtimeOptions));
    m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime);
    m_dataRpc = std::make_unique<data::DataProducerRpc>(*m_dataStore, status.instanceId);
    m_rpc->ConfigureObservation(
        {[client = m_subtasks] { return client ? client->ActiveCalls() : 0; },
         [service = m_dataRpc.get()] { return service->Snapshot().serverTransfers; },
         [client = m_dataClient] { return client ? client->Snapshot().activeTransfers : 0; }}
    );
    m_server = std::make_unique<brpc::Server>();
    if (m_server->AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
        m_server->AddService(m_dataRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        error = "向插件 Server 添加 v7 执行服务失败";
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
    }
    return true;
}

bool PluginHostGeneration::Drain()
{
    if (m_runtime) {
        m_runtime->RequestStop();
    }
    if (m_subtasks) {
        m_subtasks->CloseInvocations();
    }
    if (m_dataClient) {
        m_dataClient->Close();
    }
    if (m_dataStore) {
        m_dataStore->Close();
    }
    // 所有等待共用首次停止的剩余预算；失败返回时整代仍由 App 拥有。
    const auto deadline = m_shutdown->Deadline();
    const auto remaining = [deadline] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero())
        );
    };
    bool clean = !m_runtime || m_runtime->WaitStopped();
    if (m_subtasks) {
        if (clean) {
            m_subtasks->Close();
        }
        clean = m_subtasks->WaitDrained(remaining()) && clean;
    }
    if (m_dataClient) {
        clean = m_dataClient->WaitDrained(remaining()) && clean;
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
