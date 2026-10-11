/** @file PluginHostApp.cpp
 * @brief 通用宿主装配、失败回滚和停止资源顺序。
 */

#include "PluginHostApp.h"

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

struct PluginHostApp::Impl
{
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    struct Transition
    {
        bool completed = false;
        bool succeeded = false;
        std::string error;
    };

    struct Generation
    {
        enum class CommunicationStop
        {
            kNotStarted,
            kPending,
            kSucceeded,
            kFailed
        };
        std::shared_ptr<data::ProducerDataStore> dataStore;
        std::shared_ptr<data::DataClient> dataClient;
        std::unique_ptr<data::DataProducerRpc> dataRpc;
        std::unique_ptr<PluginRuntime> runtime;
        std::shared_ptr<TaskInvocationClient> subtasks;
        std::shared_ptr<ExecutionTracker> executions;
        std::unique_ptr<PluginRuntimeRpc> rpc;
        std::unique_ptr<RegistrationSession> registration;
        std::unique_ptr<brpc::Server> server;
        PluginHostStatus status;
        std::shared_ptr<PluginShutdown> shutdown;
        bool serverStarted = false;
        std::mutex communicationMutex;
        std::condition_variable communicationCondition;
        CommunicationStop communicationStop = CommunicationStop::kNotStarted;
        std::thread communicationThread;

        ~Generation()
        {
            if (communicationThread.joinable()) {
                if (communicationStop != CommunicationStop::kSucceeded) {
                    HostProcessExitGuard::Fail();
                }
                communicationThread.join();
            }
        }
    };

    Impl(PluginProcessOptions processOptions, PluginLoader pluginLoader)
        : options(std::move(processOptions))
        , loader(std::move(pluginLoader))
    {
        ValidatePluginProcessOptions(options);
        if (!loader) {
            throw std::invalid_argument("插件加载回调不得为空");
        }
    }

    ~Impl()
    {
        if (!Stop()) {
            // 代次仍在本对象中，在任何组件析构前失败退出，避免销毁仍被借用的动态库和服务。
            HostProcessExitGuard::Fail();
        }
    }

    bool Build(Generation& built, const std::shared_ptr<PluginShutdown>& signal, std::string& error)
    {
        built.shutdown = signal;
        auto loaded = loader(error);
        if (!loaded || (!loaded->executor && !loaded->workflow)) {
            if (error.empty()) {
                error = "插件加载器未交付执行器";
            }
            return false;
        }
        auto& status = built.status;
        status.descriptor = std::move(loaded->descriptor);
        status.instanceId = GenerateUuidV4();
        status.instanceName = options.instanceName.empty() ? status.descriptor.release.pluginId : options.instanceName;
        const auto limits = ConfigureLimits(status.descriptor, options);
        const bool hasWorkflow = loaded->workflow != nullptr;
        if (limits.maxRunning > std::numeric_limits<std::size_t>::max() - limits.maxQueued) {
            throw std::invalid_argument("运行数与排队数之和超出实例支持范围");
        }
        status.policy.maxLiveSessions = hasWorkflow
                                            ? options.maxLiveSessions
                                            : std::min(options.maxLiveSessions, limits.maxRunning + limits.maxQueued);
        auto admission =
            std::make_shared<RuntimeAdmission>(status.policy.maxLiveSessions, options.maxRetainedInputBytes);
        auto activity = std::make_shared<RuntimeActivity>(limits.maxRunning);
        data::ProducerDataOptions dataOptions;
        dataOptions.storage.directory = options.temporaryDataDirectory / status.instanceId;
        dataOptions.storage.maxTotalBytes = options.maxTemporaryDataBytes;
        dataOptions.storage.maxResultBytes = std::max(limits.maxInputBytes, limits.maxResultBytes);
        built.dataStore = std::make_shared<data::ProducerDataStore>(status.instanceId, std::move(dataOptions));
        if (!options.platformEndpoint.empty()) {
            built.dataClient = std::make_shared<data::DataClient>(options.platformEndpoint);
        }
        auto enabled = options.enabledOperations;
        if (enabled.empty()) {
            for (const auto& operation : status.descriptor.operations) {
                enabled.push_back(operation.name);
            }
        }
        std::map<std::string, PluginOperationCapability> capabilities;
        for (const auto& capability : options.operationCapabilities) {
            if (!FindPluginOperation(status.descriptor.operations, capability.operation) ||
                capability.maxInputBytes == 0 || capability.maxResultBytes == 0 ||
                capability.maxInputBytes > status.descriptor.limits.maxInputBytes ||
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
        execution.allowedThreads = options.allowedThreads;
        execution.executionTimeout = options.executionTimeout;
        execution.shutdownTimeout = options.shutdownTimeout;
        execution.shutdown = signal;
        execution.activity = activity;
        execution.admission = admission;
        if (!options.platformEndpoint.empty()) {
            built.subtasks = std::make_shared<TaskInvocationClient>(
                options.platformEndpoint, plugin::BindPluginTaskRpc(), status.instanceId
            );
        }
        built.executions = std::make_shared<ExecutionTracker>();
        if (!options.platformEndpoint.empty()) {
            built.executions->SetExitReporter(
                [client = built.subtasks](execution_contract::ExecutionState state, const std::string& nodeInstanceId) {
                    return client->Report(state, nodeInstanceId);
                }
            );
        }
        std::unique_ptr<ComputeRuntime> compute;
        std::unique_ptr<WorkflowRuntime> workflowRuntime;
        if (loaded->executor) {
            compute = std::make_unique<ComputeRuntime>(std::move(loaded->executor), std::move(execution));
        }
        PluginDataReader readData;
        if (built.dataClient) {
            readData = [client = built.dataClient](
                           const data::DataReference& reference, const std::string& nodeId,
                           std::chrono::steady_clock::time_point deadline, std::function<bool()> stop
                       ) { return client->Acquire(reference, nodeId, deadline, std::move(stop)); };
        }
        if (hasWorkflow) {
            if (options.platformEndpoint.empty()) {
                throw std::invalid_argument("Workflow 宿主必须配置本机 Platform endpoint");
            }
            WorkflowRuntimeOptions workflow;
            workflow.maxLiveSessions = status.policy.maxLiveSessions;
            workflow.admission = admission;
            workflow.maxInputBytes = limits.maxInputBytes;
            workflow.maxResultBytes = limits.maxResultBytes;
            workflow.maxRetainedInputBytes = options.maxRetainedInputBytes;
            workflow.maxCallInputBytes = options.maxCallInputBytes;
            workflow.maxCallWindow = options.maxCallWindow;
            workflow.shutdownTimeout = options.shutdownTimeout;
            workflow.shutdown = signal;
            auto gateway = std::make_shared<ChildCallGateway>(
                [client = built.subtasks](
                    execution_contract::ChildInvocation invocation, execution_contract::ExecutionDone done
                ) {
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
                readData, built.dataStore, built.executions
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
        if (built.subtasks) {
            authorize = [client = built.subtasks](execution_contract::ExecutionAuthorization& invocation) {
                return client->AuthorizeExecution(invocation, invocation.binding.nodeInstanceId);
            };
        }
        PluginRuntimeOptions runtimeOptions;
        runtimeOptions.descriptor = status.descriptor;
        runtimeOptions.instanceId = status.instanceId;
        runtimeOptions.instanceName = status.instanceName;
        runtimeOptions.policy = status.policy;
        runtimeOptions.authorize = std::move(authorize);
        runtimeOptions.executions = built.executions;
        runtimeOptions.admission = admission;
        runtimeOptions.activity = activity;
        runtimeOptions.shutdown = signal;
        runtimeOptions.dataStore = built.dataStore;
        runtimeOptions.readData = std::move(readData);
        built.runtime =
            std::make_unique<PluginRuntime>(std::move(compute), std::move(workflowRuntime), std::move(runtimeOptions));
        built.rpc = std::make_unique<PluginRuntimeRpc>(*built.runtime);
        built.dataRpc = std::make_unique<data::DataProducerRpc>(*built.dataStore, status.instanceId);
        built.rpc->ConfigureObservation(
            {[client = built.subtasks] { return client ? client->ActiveCalls() : 0; },
             [service = built.dataRpc.get()] { return service->Snapshot().serverTransfers; },
             [client = built.dataClient] { return client ? client->Snapshot().activeTransfers : 0; }}
        );
        built.server = std::make_unique<brpc::Server>();
        if (built.server->AddService(built.rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            built.server->AddService(built.dataRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            error = "向插件 Server 添加 v7 执行服务失败";
            return false;
        }
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        serverOptions.num_threads = static_cast<int>(options.rpcThreads);
        if (built.server->Start(options.listenEndpoint.c_str(), &serverOptions) != 0) {
            error = "插件监听启动失败：" + options.listenEndpoint;
            return false;
        }
        built.serverStarted = true;
        if (!options.platformEndpoint.empty()) {
            const PluginRegistrationClient client(
                {options.platformEndpoint, static_cast<int>(options.registrationTimeout.count())}
            );
            RegistrationTransport transport;
            const auto endpoint = options.advertiseEndpoint;
            transport.registerPlugin = [client, endpoint, status] {
                return client.RegisterPlugin(
                    status.descriptor, endpoint, status.instanceId, status.instanceName, status.policy
                );
            };
            transport.heartbeat = [client, endpoint, instanceId = status.instanceId] {
                return client.PluginHeartbeat(endpoint, instanceId);
            };
            RegistrationSessionOptions registration;
            registration.heartbeatInterval = options.heartbeatInterval;
            registration.initialRetryBackoff = options.registrationRetryBackoff;
            built.registration = std::make_unique<RegistrationSession>(registration, std::move(transport));
            if (!built.registration->Start()) {
                error = "插件注册维护线程启动失败";
                return false;
            }
        }
        return true;
    }

    /** @brief 调用期间不持有 App 锁；Runtime 的完成回调可查询 App。 */
    static bool Close(Generation& closing)
    {
        if (closing.runtime) {
            closing.runtime->RequestStop();
        }
        if (closing.subtasks) {
            closing.subtasks->CloseInvocations();
        }
        if (closing.dataClient) {
            closing.dataClient->Close();
        }
        if (closing.dataStore) {
            closing.dataStore->Close();
        }
        // 所有等待共用首次停止的剩余预算；失败返回时整代仍由 App 拥有。
        const auto deadline = closing.shutdown->Deadline();
        const auto remaining = [deadline] {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero())
            );
        };
        bool clean = !closing.runtime || closing.runtime->WaitStopped();
        if (closing.subtasks) {
            if (clean) {
                closing.subtasks->Close();
            }
            clean = closing.subtasks->WaitDrained(remaining()) && clean;
        }
        if (closing.dataClient) {
            clean = closing.dataClient->WaitDrained(remaining()) && clean;
        }
        if (!clean) {
            return false;
        }
        // 登记回调和 Server::Join 同样可能借用资源；独立收尾线程由整代拥有，超期不销毁它。
        std::unique_lock<std::mutex> lock(closing.communicationMutex);
        if (closing.communicationStop == Generation::CommunicationStop::kNotStarted) {
            closing.communicationStop = Generation::CommunicationStop::kPending;
            try {
                closing.communicationThread = std::thread([&closing] {
                    bool succeeded = true;
                    try {
                        if (closing.registration) {
                            closing.registration->Stop();
                        }
                        if (closing.serverStarted) {
                            closing.server->Stop(0);
                            closing.server->Join();
                        }
                    } catch (...) {
                        succeeded = false;
                    }
                    std::lock_guard<std::mutex> completedLock(closing.communicationMutex);
                    closing.communicationStop =
                        succeeded ? Generation::CommunicationStop::kSucceeded : Generation::CommunicationStop::kFailed;
                    closing.communicationCondition.notify_all();
                });
            } catch (...) {
                closing.communicationStop = Generation::CommunicationStop::kFailed;
            }
        }
        if (!closing.communicationCondition.wait_until(
                lock, deadline,
                [&closing] { return closing.communicationStop != Generation::CommunicationStop::kPending; }
            ) ||
            closing.communicationStop != Generation::CommunicationStop::kSucceeded) {
            return false;
        }
        lock.unlock();
        if (closing.communicationThread.joinable()) {
            closing.communicationThread.join();
        }
        closing.serverStarted = false;
        return true;
    }

    bool Start(std::string& error)
    {
        std::shared_ptr<Transition> starting;
        std::shared_ptr<PluginShutdown> signal;
        {
            std::unique_lock<std::mutex> lock(mutex);
            error.clear();
            if (state == State::kRunning) {
                return true;
            }
            if (state == State::kStopping) {
                error = "插件正在停止";
                return false;
            }
            if (state == State::kStarting) {
                starting = transition;
                condition.wait(lock, [&starting] { return starting->completed; });
                error = starting->error;
                return starting->succeeded;
            }
            if (!cleanupSucceeded) {
                error = "上次实际执行未排空，当前宿主拒绝重启";
                return false;
            }
            starting = std::make_shared<Transition>();
            auto preparedStop = std::make_shared<Transition>();
            if (shutdown->Deadline() != std::chrono::steady_clock::time_point::max()) {
                shutdown = std::make_shared<PluginShutdown>();
            }
            signal = shutdown;
            stopTransition = std::move(preparedStop);
            transition = starting;
            state = State::kStarting;
        }
        std::unique_ptr<Generation> built;
        bool succeeded = false;
        bool clean = true;
        std::string failure;
        try {
            built = std::make_unique<Generation>();
            succeeded = Build(*built, signal, failure);
        } catch (const std::exception& exception) {
            failure = "插件启动异常：" + std::string(exception.what());
        } catch (...) {
            failure = "插件启动发生未知异常";
        }
        if (!succeeded && built) {
            signal->Request(options.shutdownTimeout);
            clean = Close(*built);
            if (clean) {
                built.reset();
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            components = std::move(built);
            cleanupSucceeded = clean;
            state = succeeded ? State::kRunning : State::kStopped;
            starting->succeeded = succeeded;
            starting->error = succeeded ? std::string{} : std::move(failure);
            starting->completed = true;
            error = starting->error;
            condition.notify_all();
        }
        return succeeded;
    }

    bool Stop()
    {
        std::shared_ptr<Transition> stopping;
        std::unique_ptr<Generation> closing;
        std::shared_ptr<PluginShutdown> signal;
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (state == State::kStarting) {
                const auto starting = transition;
                condition.wait(lock, [&starting] { return starting->completed; });
            }
            if (state == State::kStopped && cleanupSucceeded) {
                return true;
            }
            if (state == State::kStopping) {
                stopping = transition;
                condition.wait(lock, [&stopping] { return stopping->completed; });
                return stopping->succeeded;
            }
            if (stopTransition->completed) {
                try {
                    stopTransition = std::make_shared<Transition>();
                } catch (...) {
                    return false;
                }
            }
            stopping = stopTransition;
            transition = stopping;
            state = State::kStopping;
            signal = shutdown;
            closing = std::move(components);
        }
        signal->Request(options.shutdownTimeout);
        const bool clean = Close(*closing);
        if (clean) {
            closing.reset();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!clean) {
                components = std::move(closing);
            }
            cleanupSucceeded = clean;
            state = State::kStopped;
            stopping->succeeded = clean;
            stopping->completed = true;
            condition.notify_all();
        }
        return clean;
    }

    PluginProcessOptions options;
    PluginLoader loader;
    mutable std::mutex mutex;
    std::condition_variable condition;
    State state = State::kStopped;
    bool cleanupSucceeded = true;
    std::shared_ptr<Transition> transition;
    std::shared_ptr<Transition> stopTransition;
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    std::unique_ptr<Generation> components;
};

PluginHostApp::PluginHostApp(PluginProcessOptions options, PluginLoader loader)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(loader)))
{
}

PluginHostApp::~PluginHostApp() = default;

bool PluginHostApp::Start(std::string& error)
{
    return m_impl->Start(error);
}

bool PluginHostApp::Stop()
{
    return m_impl->Stop();
}

bool PluginHostApp::RunUntilAskedToQuit()
{
    std::shared_ptr<PluginShutdown> signal;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->state != Impl::State::kRunning) {
            return false;
        }
        signal = m_impl->shutdown;
    }
    while (!brpc::IsAskedToQuit() && !signal->WaitForRequest(std::chrono::milliseconds(50))) {
    }
    return !signal->Faulted();
}

std::optional<PluginHostStatus> PluginHostApp::Status() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->state != Impl::State::kRunning) {
        return std::nullopt;
    }
    return m_impl->components->status;
}

std::shared_ptr<PluginShutdown> PluginHostApp::ShutdownSignal() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->shutdown;
}

}  // namespace dcp::plugin
