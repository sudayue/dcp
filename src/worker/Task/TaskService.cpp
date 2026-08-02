/**
 * @file TaskService.cpp
 * @brief Worker 统一 Task 业务服务实现
 *
 * 吸收原 TaskCapacity（RAII Permit 共享容量）、TaskCoordinator（异步绑定与轮询）
 * 与 TaskExecutor（Plugin 调用边界）的全部逻辑。
 */

#include "TaskService.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"
#include "Log/Log.h"

namespace dcp {

// ===========================================================================
// 内部类型（匿名命名空间）
// ===========================================================================
namespace {

/// 安全调用回调：捕获所有异常并记录日志，绝不向调用方传播
template <typename Callback, typename... Args>
void InvokeCallbackNoThrow(const char* callbackName, Callback&& callback, Args&&... args)
{
    try {
        if constexpr (std::is_constructible_v<bool, std::decay_t<Callback>>) {
            if (!static_cast<bool>(callback)) {
                return;
            }
        }
        std::forward<Callback>(callback)(std::forward<Args>(args)...);
    } catch (const std::exception& error) {
        ERRLOG("回调 [%s] 抛出异常: %s", callbackName, error.what());
    } catch (...) {
        ERRLOG("回调 [%s] 抛出未知异常", callbackName);
    }
}

// ----- 容量控制块（原 TaskCapacity） -----

struct CapacityControl
{
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable drainedCondition;
    std::size_t activeTasks = 0;
    std::size_t maxTasks = 0;
    std::uint64_t sourceGeneration = 0;
    bool closed = false;
    std::function<void(const LoadSnapshot&)> changedCallback;
};

LoadSnapshot CaptureNoLock(const CapacityControl& control)
{
    return {control.activeTasks, control.maxTasks, control.sourceGeneration};
}

/** @brief 一次执行准入的 move-only 所有权凭证 */
class Permit
{
public:
    Permit() = default;
    explicit Permit(std::shared_ptr<CapacityControl> control) : m_control(std::move(control)) {}
    ~Permit() { Release(); }

    Permit(const Permit&) = delete;
    Permit& operator=(const Permit&) = delete;
    Permit(Permit&& other) noexcept : m_control(std::move(other.m_control)) {}
    Permit& operator=(Permit&& other) noexcept
    {
        if (this != &other) {
            Release();
            m_control = std::move(other.m_control);
        }
        return *this;
    }

    explicit operator bool() const { return m_control != nullptr; }

    void Release()
    {
        if (!m_control) {
            return;
        }
        std::shared_ptr<CapacityControl> control = std::move(m_control);
        std::function<void(const LoadSnapshot&)> callback;
        LoadSnapshot snapshot;
        {
            std::lock_guard<bthread::Mutex> lock(control->mutex);
            if (control->activeTasks == 0) {
                return;
            }
            --control->activeTasks;
            ++control->sourceGeneration;
            callback = control->changedCallback;
            snapshot = CaptureNoLock(*control);
        }
        control->drainedCondition.notify_all();
        InvokeCallbackNoThrow("TaskService.PermitRelease", callback, snapshot);
    }

private:
    std::shared_ptr<CapacityControl> m_control;
};

// ----- 插件执行目标 -----

struct PluginExecutionTarget
{
    std::string routeKey;
    std::string instanceId;
    std::string rpcEndpoint;
    worker::TimePoint leaseDeadline;
};

// ----- 分发与查询结果 -----

enum class DispatchStatus
{
    kAccepted,
    kRejected,
    kUncertain,
};

struct DispatchResult
{
    DispatchStatus status = DispatchStatus::kRejected;
    std::string message;
};

enum class QueryStatus
{
    kFound,
    kNotFound,
    kUnavailable,
};

struct QueryResult
{
    QueryStatus status = QueryStatus::kUnavailable;
    TaskExecutionState state = TaskExecutionState::kUnspecified;
    std::uint32_t progressPercent = 0;
    std::string result;
    std::string errorMessage;
};

// ----- 绑定阶段与快照 -----

enum class BindingPhase
{
    kDispatching,
    kQuerying,
    kTerminal,
};

struct BindingSnapshot
{
    std::string jobId;
    std::string routeKey;
    std::string instanceId;
    std::string rpcEndpoint;
    worker::TimePoint leaseDeadline;
    BindingPhase phase = BindingPhase::kDispatching;
    TaskExecutionState state = TaskExecutionState::kPending;
    std::uint32_t progressPercent = 0;
    std::string result;
    std::string errorMessage;
    std::uint64_t nextEventRevision = 1;
    std::uint32_t consecutiveQueryFailures = 0;
    ResultStatus startStatus{ResultCode::kUnavailable, "任务正在分发"};
    WorkerExecutionFailureReason startFailureReason = WorkerExecutionFailureReason::kRejected;
};

// ----- 请求指纹 -----

struct RequestFingerprint
{
    std::array<std::uint64_t, 2> values{};
    std::size_t payloadBytes = 0;

    bool operator==(const RequestFingerprint& other) const
    {
        return values == other.values && payloadBytes == other.payloadBytes;
    }
};

RequestFingerprint FingerprintRequest(const std::string& routeKey, const std::string& payloadJson)
{
    constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
    constexpr std::array<std::uint64_t, 2> kSeeds = {1469598103934665603ULL, 7809847782465536322ULL};
    RequestFingerprint fingerprint;
    fingerprint.values = kSeeds;
    fingerprint.payloadBytes = payloadJson.size();
    const auto append = [&](std::string_view value) {
        for (const unsigned char byte : value) {
            fingerprint.values[0] = (fingerprint.values[0] ^ byte) * kFnvPrime;
            fingerprint.values[1] = (fingerprint.values[1] + byte) * kFnvPrime;
        }
    };
    append(routeKey);
    fingerprint.values[0] = (fingerprint.values[0] ^ 0U) * kFnvPrime;
    fingerprint.values[1] = (fingerprint.values[1] + 0U) * kFnvPrime;
    append(payloadJson);
    return fingerprint;
}

// ----- 绑定更新 -----

struct BindingUpdate
{
    std::optional<WorkerTaskEvent> event;
    bool invalidResult = false;
    std::optional<Permit> releasedPermit;
};

// ----- 拥有绑定 -----

struct OwnedBinding
{
    BindingSnapshot snapshot;
    RequestFingerprint requestFingerprint;
    Permit permit;
    std::chrono::steady_clock::time_point terminalAt;
    std::size_t resultBytes = 0;
};

// ----- 轮询目标 -----

struct PollTarget
{
    std::string jobId;
    PluginExecutionTarget target;
};

bool IsTerminal(TaskExecutionState state)
{
    return state == TaskExecutionState::kSucceeded || state == TaskExecutionState::kFailed;
}

void WriteStatus(ResultCode code, const std::string& message, ResultStatus& status)
{
    status.code = code;
    status.message = message;
}

}  // namespace

// ===========================================================================
// TaskService::Impl
// ===========================================================================

struct TaskService::Impl
{
    class DispatchOwnerGuard
    {
    public:
        explicit DispatchOwnerGuard(Impl& service) : m_service(service) {}
        ~DispatchOwnerGuard()
        {
            {
                std::lock_guard<bthread::Mutex> lock(m_service.mutex);
                if (m_service.activeDispatches > 0) {
                    --m_service.activeDispatches;
                }
            }
            m_service.bindingCondition.notify_all();
        }

        DispatchOwnerGuard(const DispatchOwnerGuard&) = delete;
        DispatchOwnerGuard& operator=(const DispatchOwnerGuard&) = delete;

    private:
        Impl& m_service;
    };

    // ----- 配置 -----
    TaskServiceOptions options;
    PluginService& plugins;

    // ----- 容量（原 TaskCapacity） -----
    std::shared_ptr<CapacityControl> capacity;

    // ----- 绑定表（原 TaskCoordinator） -----
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable bindingCondition;
    std::unordered_map<std::string, OwnedBinding> bindings;
    std::deque<std::string> terminalOrder;
    std::size_t totalResultBytes = 0;
    std::function<void(const WorkerTaskEvent&)> eventCallback;
    std::size_t activeDispatches = 0;

    // ----- 后台轮询 -----
    std::atomic<bool> running{false};
    std::atomic<TaskServiceState> state{TaskServiceState::kCreated};
    bool monitorStarted = false;
    bthread_t monitorBthread{};
    bthread::Mutex waitMutex;
    bthread::ConditionVariable waitCondition;
    bthread::Mutex lifecycleMutex;
    bthread::ConditionVariable lifecycleCondition;

    // ----- 时钟（可注入） -----
    std::function<std::chrono::steady_clock::time_point()> clockNow = []() { return std::chrono::steady_clock::now(); };

    // ----- 构造 -----
    Impl(TaskServiceOptions opts, PluginService& pluginService)
        : options(std::move(opts)), plugins(pluginService), capacity(std::make_shared<CapacityControl>())
    {
        capacity->maxTasks = std::max<std::size_t>(1, options.maxTasks);
        options.pollInterval = std::max(std::chrono::milliseconds(1), options.pollInterval);
        options.maxConcurrentPolls = std::max<std::size_t>(1, options.maxConcurrentPolls);
        options.maxPollsPerCycle = std::max<std::size_t>(1, options.maxPollsPerCycle);
        options.queryFailureThreshold = std::max<std::uint32_t>(1, options.queryFailureThreshold);
        options.terminalRetention = std::max(std::chrono::milliseconds(0), options.terminalRetention);
        options.cleanupBatchSize = std::max<std::size_t>(1, options.cleanupBatchSize);

        // 注册 Plugin 移除回调
        plugins.SetRemovedCallback([this](const worker::PluginRemoved& removed) { HandlePluginRemoved(removed); });
    }

    ~Impl()
    {
        Stop();
        plugins.SetRemovedCallback(nullptr);
    }

    // ----- 容量操作 -----

    std::optional<Permit> TryAcquire()
    {
        std::function<void(const LoadSnapshot&)> callback;
        LoadSnapshot snapshot;
        {
            std::lock_guard<bthread::Mutex> lock(capacity->mutex);
            if (capacity->closed || capacity->activeTasks >= capacity->maxTasks) {
                return std::nullopt;
            }
            ++capacity->activeTasks;
            ++capacity->sourceGeneration;
            callback = capacity->changedCallback;
            snapshot = CaptureNoLock(*capacity);
        }
        InvokeCallbackNoThrow("TaskService.Acquire", callback, snapshot);
        return Permit(capacity);
    }

    LoadSnapshot CaptureCapacity() const
    {
        std::lock_guard<bthread::Mutex> lock(capacity->mutex);
        return CaptureNoLock(*capacity);
    }

    void CloseCapacity()
    {
        std::lock_guard<bthread::Mutex> lock(capacity->mutex);
        capacity->closed = true;
    }

    // ----- 生命周期 -----

    bool Start()
    {
        TaskServiceState expectedState = TaskServiceState::kCreated;
        if (!state.compare_exchange_strong(expectedState, TaskServiceState::kRunning)) {
            return expectedState == TaskServiceState::kRunning;
        }
        bool expected = false;
        if (!running.compare_exchange_strong(expected, true)) {
            return true;
        }
        if (bthread_start_background(&monitorBthread, nullptr, &Impl::MonitorRoutine, this) != 0) {
            running.store(false);
            state.store(TaskServiceState::kCreated);
            return false;
        }
        monitorStarted = true;
        return true;
    }

    void Stop()
    {
        TaskServiceState currentState = state.load();
        while (currentState != TaskServiceState::kStopping && currentState != TaskServiceState::kStopped &&
               !state.compare_exchange_weak(currentState, TaskServiceState::kStopping)) {
        }
        if (currentState == TaskServiceState::kStopped) {
            return;
        }
        if (currentState == TaskServiceState::kStopping) {
            std::unique_lock<bthread::Mutex> lock(lifecycleMutex);
            lifecycleCondition.wait(lock, [this]() { return state.load() == TaskServiceState::kStopped; });
            return;
        }

        CloseCapacity();
        {
            std::lock_guard<bthread::Mutex> lock(waitMutex);
            running.store(false, std::memory_order_release);
        }
        waitCondition.notify_all();
        if (monitorStarted) {
            bthread_join(monitorBthread, nullptr);
            monitorStarted = false;
        }
        std::vector<BindingUpdate> stopUpdates;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            stopUpdates.reserve(bindings.size());
            for (auto& [jobId, binding] : bindings) {
                (void)jobId;
                if (binding.snapshot.phase == BindingPhase::kTerminal) {
                    continue;
                }
                BindingUpdate update;
                binding.snapshot.state = TaskExecutionState::kFailed;
                binding.snapshot.progressPercent = 100;
                binding.snapshot.result.clear();
                binding.snapshot.errorMessage = "Worker stopping";
                if (binding.snapshot.phase == BindingPhase::kDispatching) {
                    binding.snapshot.startStatus = {ResultCode::kUnavailable, "Worker stopping"};
                    binding.snapshot.startFailureReason = WorkerExecutionFailureReason::kRejected;
                }
                update.event = WorkerTaskEvent{binding.snapshot.jobId,           binding.snapshot.state,
                                               binding.snapshot.progressPercent, {},
                                               binding.snapshot.errorMessage,    binding.snapshot.nextEventRevision++};
                MarkTerminalNoLock(&binding, &update);
                stopUpdates.push_back(std::move(update));
            }
        }
        bindingCondition.notify_all();
        for (auto& update : stopUpdates) {
            PublishUpdate(std::move(update));
        }
        {
            std::unique_lock<bthread::Mutex> lock(mutex);
            bindingCondition.wait(lock, [this]() { return activeDispatches == 0; });
        }
        {
            std::unique_lock<bthread::Mutex> lock(capacity->mutex);
            capacity->drainedCondition.wait(lock, [this]() { return capacity->activeTasks == 0; });
        }
        state.store(TaskServiceState::kStopped);
        lifecycleCondition.notify_all();
    }

    bool IsAccepting() const
    {
        const TaskServiceState currentState = state.load(std::memory_order_acquire);
        return currentState == TaskServiceState::kCreated || currentState == TaskServiceState::kRunning;
    }

    // ----- 同步计算 -----

    TaskCalculateResult Calculate(const TaskCalculateCommand& command)
    {
        TaskCalculateResult result;
        if (!IsAccepting()) {
            result.status = {ResultCode::kUnavailable, "Worker stopping"};
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
        if (!IsValidRouteKey(command.routeKey) || payload.is_discarded() || !payload.is_object()) {
            result.status = {ResultCode::kInvalidArgument, "route_key 或 JSON payload 无效"};
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        std::optional<Permit> permit = TryAcquire();
        if (!permit.has_value()) {
            result.status = {ResultCode::kUnavailable, "Worker 任务容量已满"};
            result.failureReason = WorkerExecutionFailureReason::kCapacityExhausted;
            return result;
        }
        PluginCalculationResult plugin;
        try {
            const auto target = SelectTarget(command.routeKey);
            if (!target.has_value()) {
                result.status = {ResultCode::kNotFound, "route_key 无可用 Plugin 实例"};
                result.failureReason = WorkerExecutionFailureReason::kRejected;
                return result;
            }
            plugin = plugins.Calculate({target->instanceId, target->rpcEndpoint}, command.payloadJson);
        } catch (const std::exception& error) {
            result.status = {ResultCode::kInternalError, std::string("Plugin 同步执行异常: ") + error.what()};
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        } catch (...) {
            result.status = {ResultCode::kInternalError, "Plugin 同步执行发生未知异常"};
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        }
        if (plugin.status == PluginRpcStatus::kTransportFailure) {
            result.status = {ResultCode::kUnavailable, "Plugin 同步执行 RPC 失败: " + plugin.errorMessage};
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        if (plugin.status == PluginRpcStatus::kRejected) {
            result.status = {ResultCode::kUnavailable, plugin.errorMessage};
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        result.status = {ResultCode::kOk, ""};
        result.resultJson = plugin.resultJson;
        result.failureReason = WorkerExecutionFailureReason::kNone;
        return result;
    }

    // ----- 异步启动 -----

    TaskStartResult StartTask(const TaskStartCommand& command)
    {
        TaskStartResult result;
        if (!IsAccepting()) {
            result.status = {ResultCode::kUnavailable, "Worker stopping"};
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
        if (command.jobId.empty() || !IsValidRouteKey(command.routeKey) || payload.is_discarded() ||
            !payload.is_object()) {
            WriteStatus(ResultCode::kInvalidArgument, "任务字段无效", result.status);
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }

        const RequestFingerprint requestFingerprint = FingerprintRequest(command.routeKey, command.payloadJson);
        const auto writeExistingResult = [&](const OwnedBinding& existing) {
            const bool isSameTask =
                existing.snapshot.routeKey == command.routeKey && existing.requestFingerprint == requestFingerprint;
            if (isSameTask) {
                result.status = existing.snapshot.startStatus;
                result.failureReason = existing.snapshot.startFailureReason;
            } else {
                WriteStatus(ResultCode::kInvalidArgument, "job_id 已绑定不同任务", result.status);
                result.failureReason = WorkerExecutionFailureReason::kRejected;
            }
        };

        {
            std::unique_lock<bthread::Mutex> lock(mutex);
            CleanupTerminalNoLock(clockNow());
            auto existing = bindings.find(command.jobId);
            while (existing != bindings.end() && existing->second.snapshot.phase == BindingPhase::kDispatching) {
                const bool isSameTask = existing->second.snapshot.routeKey == command.routeKey &&
                                        existing->second.requestFingerprint == requestFingerprint;
                if (!isSameTask) {
                    WriteStatus(ResultCode::kInvalidArgument, "job_id 已绑定不同任务", result.status);
                    result.failureReason = WorkerExecutionFailureReason::kRejected;
                    return result;
                }
                bindingCondition.wait(lock);
                existing = bindings.find(command.jobId);
            }
            if (existing != bindings.end()) {
                writeExistingResult(existing->second);
                return result;
            }
            // 锁内创建 dispatch reservation（kDispatching 占位）
            OwnedBinding binding;
            binding.snapshot.jobId = command.jobId;
            binding.snapshot.routeKey = command.routeKey;
            binding.requestFingerprint = requestFingerprint;
            bindings.emplace(command.jobId, std::move(binding));
            ++activeDispatches;
        }
        DispatchOwnerGuard dispatchOwner(*this);

        // 仅 reservation owner：选择 Plugin 实例（锁外）
        std::optional<PluginExecutionTarget> target;
        try {
            target = SelectTarget(command.routeKey);
        } catch (const std::exception& error) {
            const ResultStatus status{ResultCode::kInternalError, std::string("选择 Plugin 实例异常: ") + error.what()};
            PublishUpdate(FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kInternal));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        } catch (...) {
            const ResultStatus status{ResultCode::kInternalError, "选择 Plugin 实例发生未知异常"};
            PublishUpdate(FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kInternal));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        }
        if (!target.has_value()) {
            const ResultStatus status{ResultCode::kNotFound, "route_key 无可用 Plugin 实例"};
            PublishUpdate(FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kRejected));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }

        // 仅 reservation owner：申请共享容量（锁外）
        std::optional<Permit> permit = TryAcquire();
        if (!permit.has_value()) {
            const ResultStatus status{ResultCode::kUnavailable, "Worker 任务容量已满"};
            PublishUpdate(
                FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kCapacityExhausted));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kCapacityExhausted;
            return result;
        }

        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto binding = bindings.find(command.jobId);
            if (binding == bindings.end() || binding->second.snapshot.phase == BindingPhase::kTerminal) {
                if (binding != bindings.end()) {
                    result.status = binding->second.snapshot.startStatus;
                    result.failureReason = binding->second.snapshot.startFailureReason;
                } else {
                    WriteStatus(ResultCode::kInternalError, "任务绑定在分发期间丢失", result.status);
                    result.failureReason = WorkerExecutionFailureReason::kInternal;
                }
                bindingCondition.notify_all();
                return result;
            }
            binding->second.snapshot.instanceId = target->instanceId;
            binding->second.snapshot.rpcEndpoint = target->rpcEndpoint;
            binding->second.snapshot.leaseDeadline = target->leaseDeadline;
            binding->second.permit = std::move(*permit);
        }

        DispatchResult startResult;
        try {
            startResult = DispatchStartExecution(*target, command.jobId, command.payloadJson);
        } catch (const std::exception& error) {
            const ResultStatus status{ResultCode::kInternalError, std::string("执行分发异常: ") + error.what()};
            PublishUpdate(FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kInternal));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        } catch (...) {
            const ResultStatus status{ResultCode::kInternalError, "执行分发未知异常"};
            PublishUpdate(FailTask(command.jobId, status.message, status, WorkerExecutionFailureReason::kInternal));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            return result;
        }
        if (startResult.status == DispatchStatus::kRejected) {
            const std::string rejectionMessage =
                startResult.message.empty() ? "Plugin 拒绝启动任务" : startResult.message;
            const ResultStatus status{ResultCode::kUnavailable, rejectionMessage};
            PublishUpdate(FailTask(command.jobId, rejectionMessage, status, WorkerExecutionFailureReason::kRejected));
            result.status = status;
            result.failureReason = WorkerExecutionFailureReason::kRejected;
            return result;
        }
        const std::string message =
            startResult.status == DispatchStatus::kUncertain ? "任务已绑定，等待原实例确认" : "任务已接受";
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto binding = bindings.find(command.jobId);
            if (binding == bindings.end()) {
                WriteStatus(ResultCode::kInternalError, "任务绑定在分发期间丢失", result.status);
                result.failureReason = WorkerExecutionFailureReason::kInternal;
                bindingCondition.notify_all();
                return result;
            }
            if (binding->second.snapshot.phase == BindingPhase::kTerminal) {
                result.status = binding->second.snapshot.startStatus;
                result.failureReason = binding->second.snapshot.startFailureReason;
                bindingCondition.notify_all();
                return result;
            }
            binding->second.snapshot.phase = BindingPhase::kQuerying;
            WriteStatus(ResultCode::kOk, message, binding->second.snapshot.startStatus);
            binding->second.snapshot.startFailureReason = WorkerExecutionFailureReason::kNone;
        }
        bindingCondition.notify_all();
        WriteStatus(ResultCode::kOk, message, result.status);
        result.failureReason = WorkerExecutionFailureReason::kNone;
        return result;
    }

    // ----- 查询 -----

    TaskQueryResult GetTask(const TaskQuery& query)
    {
        TaskQueryResult result;
        if (!IsAccepting()) {
            WriteStatus(ResultCode::kUnavailable, "Worker stopping", result.status);
            return result;
        }
        std::lock_guard<bthread::Mutex> lock(mutex);
        CleanupTerminalNoLock(clockNow());
        const auto binding = bindings.find(query.jobId);
        if (binding == bindings.end()) {
            WriteStatus(ResultCode::kNotFound, "任务不存在", result.status);
            return result;
        }
        WriteStatus(ResultCode::kOk, "ok", result.status);
        result.jobId = binding->second.snapshot.jobId;
        result.state = binding->second.snapshot.state;
        result.progressPercent = binding->second.snapshot.progressPercent;
        result.resultJson = binding->second.snapshot.result;
        result.errorMessage = binding->second.snapshot.errorMessage;
        return result;
    }

    // ----- 实例失效 -----

    void FailBindingsForInstance(const std::string& instanceId, const std::string& errorMessage)
    {
        std::vector<std::string> jobIds;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            for (const auto& binding : bindings) {
                if (binding.second.snapshot.instanceId == instanceId && !IsTerminal(binding.second.snapshot.state)) {
                    jobIds.push_back(binding.first);
                }
            }
        }
        for (const auto& jobId : jobIds) {
            PublishUpdate(FailTask(jobId, errorMessage));
        }
    }

    // ----- Plugin 调用边界（原 TaskExecutor 私有方法） -----

    std::optional<PluginExecutionTarget> SelectTarget(const std::string& routeKey)
    {
        const auto instance = plugins.SelectInstance(routeKey);
        if (!instance.has_value()) {
            return std::nullopt;
        }
        return PluginExecutionTarget{routeKey, instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};
    }

    DispatchResult DispatchStartExecution(const PluginExecutionTarget& target, const std::string& jobId,
                                          const std::string& payloadJson)
    {
        const worker::PluginTarget pluginTarget{target.instanceId, target.rpcEndpoint};
        const PluginStartResult startResult = plugins.StartExecution(pluginTarget, jobId, payloadJson);
        if (!startResult.rpcSucceeded) {
            return {DispatchStatus::kUncertain, startResult.rpcErrorMessage};
        }
        if (!startResult.accepted) {
            return {DispatchStatus::kRejected, startResult.pluginErrorMessage};
        }
        return {DispatchStatus::kAccepted, {}};
    }

    QueryResult DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId)
    {
        const worker::PluginTarget pluginTarget{target.instanceId, target.rpcEndpoint};
        QueryResult result;
        PluginQueryResult plugin;
        try {
            plugin = plugins.GetExecution(pluginTarget, jobId);
        } catch (const std::exception& error) {
            ERRLOG("查询 Plugin Execution 异常: job_id=%s error=%s", jobId.c_str(), error.what());
            return result;
        } catch (...) {
            ERRLOG("查询 Plugin Execution 发生未知异常: job_id=%s", jobId.c_str());
            return result;
        }
        if (!plugin.rpcSucceeded) {
            return result;
        }
        if (!plugin.found) {
            result.status = QueryStatus::kNotFound;
            return result;
        }
        result.status = QueryStatus::kFound;
        result.state = static_cast<TaskExecutionState>(plugin.state);
        result.progressPercent = plugin.progressPercent;
        result.result = plugin.resultJson;
        if (result.state == TaskExecutionState::kFailed) {
            result.errorMessage = plugin.errorMessage;
        }
        return result;
    }

    void HandlePluginRemoved(const worker::PluginRemoved& removed)
    {
        const char* taskErrorMessage = "Plugin 实例已失效";
        switch (removed.reason) {
            case worker::PluginRemovalReason::kExplicitUnregister:
                taskErrorMessage = "Plugin 实例已注销";
                break;
            case worker::PluginRemovalReason::kLeaseExpired:
                taskErrorMessage = "Plugin 租约已过期";
                break;
            case worker::PluginRemovalReason::kHealthCheckFailed:
                taskErrorMessage = "Plugin 实例健康检查失败";
                break;
            case worker::PluginRemovalReason::kExecutionQueryFailed:
                taskErrorMessage = "Plugin 实例已失效";
                break;
            case worker::PluginRemovalReason::kWorkerStopping:
                taskErrorMessage = "Worker 正在停止";
                break;
        }
        FailBindingsForInstance(removed.instance.instanceId, taskErrorMessage);
    }

    // ----- 后台轮询 -----

    static void* MonitorRoutine(void* argument)
    {
        auto* impl = static_cast<Impl*>(argument);
        while (impl->running.load(std::memory_order_acquire)) {
            impl->PollOnceImpl(true);
            std::unique_lock<bthread::Mutex> lock(impl->waitMutex);
            impl->waitCondition.wait_for(lock, static_cast<int64_t>(impl->options.pollInterval.count()) * 1000);
        }
        return nullptr;
    }

    void PollOnce() { PollOnceImpl(false); }

    void PollOnceImpl(bool stopAware)
    {
        std::map<std::string, std::deque<PollTarget>> bindingsByInstance;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            for (const auto& binding : bindings) {
                if (binding.second.snapshot.phase == BindingPhase::kQuerying) {
                    PollTarget pollTarget{binding.first,
                                          {binding.second.snapshot.routeKey, binding.second.snapshot.instanceId,
                                           binding.second.snapshot.rpcEndpoint, binding.second.snapshot.leaseDeadline}};
                    bindingsByInstance[pollTarget.target.instanceId].push_back(std::move(pollTarget));
                }
            }
        }

        std::vector<PollTarget> selectedTargets;
        selectedTargets.reserve(options.maxPollsPerCycle);
        while (!bindingsByInstance.empty() && selectedTargets.size() < options.maxPollsPerCycle) {
            for (auto instance = bindingsByInstance.begin(); instance != bindingsByInstance.end();) {
                selectedTargets.push_back(std::move(instance->second.front()));
                instance->second.pop_front();
                if (instance->second.empty()) {
                    instance = bindingsByInstance.erase(instance);
                } else {
                    ++instance;
                }
                if (selectedTargets.size() >= options.maxPollsPerCycle) {
                    break;
                }
            }
        }

        for (std::size_t windowStart = 0; windowStart < selectedTargets.size();
             windowStart += options.maxConcurrentPolls) {
            if (stopAware && !running.load(std::memory_order_acquire)) {
                break;
            }
            const std::size_t windowEnd = std::min(selectedTargets.size(), windowStart + options.maxConcurrentPolls);
            std::vector<PollContext> contexts(windowEnd - windowStart);
            std::vector<bthread_t> bthreads(windowEnd - windowStart);
            std::vector<bool> started(windowEnd - windowStart, false);
            for (std::size_t index = windowStart; index < windowEnd; ++index) {
                const std::size_t contextIndex = index - windowStart;
                contexts[contextIndex] = {this, selectedTargets[index]};
                if (bthread_start_background(&bthreads[contextIndex], nullptr, &Impl::PollBindingRoutine,
                                             &contexts[contextIndex]) == 0) {
                    started[contextIndex] = true;
                } else {
                    PollBinding(selectedTargets[index]);
                }
            }
            for (std::size_t index = 0; index < started.size(); ++index) {
                if (started[index]) {
                    bthread_join(bthreads[index], nullptr);
                }
            }
        }
    }

    struct PollContext
    {
        Impl* impl = nullptr;
        PollTarget pollTarget;
    };

    static void* PollBindingRoutine(void* argument)
    {
        auto* context = static_cast<PollContext*>(argument);
        context->impl->PollBinding(context->pollTarget);
        return nullptr;
    }

    void PollBinding(const PollTarget& pollTarget)
    {
        const QueryResult queryResult = DispatchGetExecution(pollTarget.target, pollTarget.jobId);
        if (queryResult.status == QueryStatus::kFound) {
            BindingUpdate update = ApplyQueryResult(pollTarget.jobId, queryResult);
            if (update.invalidResult) {
                HandleQueryFailure(pollTarget.jobId, pollTarget.target);
            } else {
                PublishUpdate(std::move(update));
            }
            return;
        }
        if (queryResult.status == QueryStatus::kNotFound) {
            PublishUpdate(FailTask(pollTarget.jobId, "原 Plugin 实例中不存在 Execution"));
            return;
        }
        HandleQueryFailure(pollTarget.jobId, pollTarget.target);
    }

    void HandleQueryFailure(const std::string& jobId, const PluginExecutionTarget& target)
    {
        bool reachedThreshold = false;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto binding = bindings.find(jobId);
            if (binding != bindings.end() && binding->second.snapshot.phase == BindingPhase::kQuerying) {
                ++binding->second.snapshot.consecutiveQueryFailures;
                reachedThreshold = binding->second.snapshot.consecutiveQueryFailures >= options.queryFailureThreshold;
            }
        }
        if (!reachedThreshold) {
            return;
        }
        // 驱逐不健康实例
        plugins.Evict({target.instanceId, target.rpcEndpoint, target.leaseDeadline},
                      worker::PluginRemovalReason::kExecutionQueryFailed);
        PublishUpdate(FailTask(jobId, "查询 Plugin Execution 连续失败"));
    }

    BindingUpdate ApplyQueryResult(const std::string& jobId, const QueryResult& queryResult)
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        const auto binding = bindings.find(jobId);
        if (binding == bindings.end() || binding->second.snapshot.phase != BindingPhase::kQuerying) {
            return {};
        }
        OwnedBinding& ownedBinding = binding->second;
        BindingSnapshot& current = ownedBinding.snapshot;
        const TaskExecutionState nextState = queryResult.state;
        const bool validTransition = current.state == TaskExecutionState::kPending
                                         ? nextState == TaskExecutionState::kPending ||
                                               nextState == TaskExecutionState::kRunning || IsTerminal(nextState)
                                         : current.state == TaskExecutionState::kRunning &&
                                               (nextState == TaskExecutionState::kRunning || IsTerminal(nextState));
        if (!validTransition || queryResult.progressPercent > 100 ||
            queryResult.progressPercent < current.progressPercent ||
            (nextState == TaskExecutionState::kFailed && queryResult.errorMessage.empty())) {
            BindingUpdate update;
            update.invalidResult = true;
            return update;
        }
        current.consecutiveQueryFailures = 0;
        if (nextState == current.state && queryResult.progressPercent == current.progressPercent) {
            return {};
        }
        const std::size_t resultBytes = queryResult.result.size();
        const bool oversizedResult = resultBytes > options.maxResultBytesPerTask;
        current.state = oversizedResult ? TaskExecutionState::kFailed : nextState;
        current.progressPercent = queryResult.progressPercent;
        if (oversizedResult) {
            current.progressPercent = 100;
            current.result.clear();
            current.errorMessage = "任务结果超过 Worker 保留上限";
        } else {
            current.result = queryResult.result;
            current.errorMessage = queryResult.errorMessage;
        }
        WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                              current.result, current.errorMessage, current.nextEventRevision++};
        BindingUpdate update;
        update.event = std::move(event);
        if (IsTerminal(current.state)) {
            ownedBinding.resultBytes = current.result.size();
            MarkTerminalNoLock(&ownedBinding, &update);
            CleanupTerminalNoLock(clockNow());
        }
        return update;
    }

    BindingUpdate FailTask(const std::string& jobId, const std::string& errorMessage,
                           std::optional<ResultStatus> startStatus = std::nullopt,
                           WorkerExecutionFailureReason startFailureReason = WorkerExecutionFailureReason::kRejected)
    {
        std::unique_lock<bthread::Mutex> lock(mutex);
        const auto binding = bindings.find(jobId);
        if (binding == bindings.end() || binding->second.snapshot.phase == BindingPhase::kTerminal) {
            return {};
        }
        OwnedBinding& ownedBinding = binding->second;
        BindingSnapshot& current = ownedBinding.snapshot;
        const bool completedDispatch = current.phase == BindingPhase::kDispatching;
        current.state = TaskExecutionState::kFailed;
        current.progressPercent = 100;
        current.result.clear();
        current.errorMessage = errorMessage;
        if (completedDispatch) {
            current.startStatus = startStatus.value_or(ResultStatus{ResultCode::kUnavailable, errorMessage});
            current.startFailureReason = startFailureReason;
        }
        WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                              current.result, current.errorMessage, current.nextEventRevision++};
        BindingUpdate update;
        update.event = std::move(event);
        MarkTerminalNoLock(&ownedBinding, &update);
        CleanupTerminalNoLock(clockNow());
        lock.unlock();
        if (completedDispatch) {
            bindingCondition.notify_all();
        }
        return update;
    }

    void PublishUpdate(BindingUpdate update)
    {
        std::function<void(const WorkerTaskEvent&)> callback;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            callback = eventCallback;
        }
        if (update.event.has_value()) {
            InvokeCallbackNoThrow("TaskService.TaskEvent", callback, *update.event);
        }
    }

    void CleanupTerminalNoLock(std::chrono::steady_clock::time_point now)
    {
        std::size_t removedCount = 0;
        while (!terminalOrder.empty() && removedCount < options.cleanupBatchSize) {
            const auto binding = bindings.find(terminalOrder.front());
            if (binding == bindings.end() || binding->second.snapshot.phase != BindingPhase::kTerminal) {
                terminalOrder.pop_front();
                continue;
            }
            const bool retentionExpired = binding->second.terminalAt + options.terminalRetention <= now;
            const bool countExceeded = terminalOrder.size() > options.maxTerminalTasks;
            const bool bytesExceeded = totalResultBytes > options.maxTotalResultBytes;
            if (!retentionExpired && !countExceeded && !bytesExceeded) {
                break;
            }
            totalResultBytes -= binding->second.resultBytes;
            binding->second.snapshot.result.clear();
            binding->second.resultBytes = 0;
            terminalOrder.pop_front();
            ++removedCount;
        }
    }

    void MarkTerminalNoLock(OwnedBinding* binding, BindingUpdate* update)
    {
        binding->snapshot.phase = BindingPhase::kTerminal;
        binding->terminalAt = clockNow();
        totalResultBytes += binding->resultBytes;
        terminalOrder.push_back(binding->snapshot.jobId);
        update->releasedPermit.emplace(std::move(binding->permit));
    }
};

// ===========================================================================
// TaskService 公共接口
// ===========================================================================

TaskService::TaskService(TaskServiceOptions options, PluginService& plugins)
    : m_impl(std::make_unique<Impl>(std::move(options), plugins))
{
}

TaskService::~TaskService() = default;

bool TaskService::Start()
{
    return m_impl->Start();
}

void TaskService::Stop()
{
    m_impl->Stop();
}

TaskCalculateResult TaskService::Calculate(const TaskCalculateCommand& command)
{
    return m_impl->Calculate(command);
}

TaskStartResult TaskService::StartTask(const TaskStartCommand& command)
{
    return m_impl->StartTask(command);
}

TaskQueryResult TaskService::GetTask(const TaskQuery& query)
{
    return m_impl->GetTask(query);
}

TaskServiceState TaskService::GetState() const
{
    return m_impl->state.load();
}

LoadSnapshot TaskService::CaptureLoadSnapshot() const
{
    return m_impl->CaptureCapacity();
}

std::size_t TaskService::ActiveTaskCount() const
{
    return m_impl->CaptureCapacity().activeTasks;
}

std::size_t TaskService::MaxTaskCount() const
{
    return m_impl->CaptureCapacity().maxTasks;
}

void TaskService::SetTaskEventCallback(std::function<void(const WorkerTaskEvent&)> callback)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    m_impl->eventCallback = std::move(callback);
}

void TaskService::SetTaskLoadChangedCallback(std::function<void()> callback)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->capacity->mutex);
    if (!callback) {
        m_impl->capacity->changedCallback = {};
        return;
    }
    m_impl->capacity->changedCallback = [callback = std::move(callback)](const LoadSnapshot& /*snapshot*/) {
        callback();
    };
}

void TaskService::PollOnce()
{
    m_impl->PollOnce();
}

}  // namespace dcp
