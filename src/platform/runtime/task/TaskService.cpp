/** @file TaskService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "TaskService.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "core/task/TaskAdmission.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;

struct TaskService::Impl : std::enable_shared_from_this<Impl>
{
    class Permit
    {
    public:
        explicit Permit(std::shared_ptr<Impl> service)
            : m_service(std::move(service))
        {
        }
        Permit(Permit&& other) noexcept
            : m_service(std::move(other.m_service))
        {
        }
        Permit& operator=(Permit&&) = delete;
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        ~Permit()
        {
            if (m_service) {
                std::lock_guard<std::mutex> lock(m_service->mutex);
                m_service->admission.Release();
                m_service->condition.notify_all();
            }
        }

    private:
        std::shared_ptr<Impl> m_service;
    };

    struct Call
    {
        Call(Permit admitted, ExecutionDone completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        ~Call()
        {
            done = {};
            reservation.reset();
            if (scope) {
                owner->DrainTransport(*scope);
            }
        }
        void Complete(ExecutionOutcome result)
        {
            if (!executionSent && !result.IsSucceeded() && !result.ExecutionMayContinue()) {
                result.ConfirmNotStarted();
            }
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            if (scope) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                const auto found = owner->scopes.find(scope->scopeId);
                if (found != owner->scopes.end() && found->second.scope == *scope) {
                    found->second.logicalClosed = true;
                    if (!found->second.terminalCode) {
                        found->second.terminalCode = result.Code();
                    }
                    if (result.WasNotStarted()) {
                        found->second.phase = execution_contract::ExecutionPhase::kDrained;
                    }
                }
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("TaskService 完成通知发生异常");
            }
        }
        // 先清理上游捕获，再归还插件预留，最后归还 Permit；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
        Permit permit;
        std::shared_ptr<Impl> owner;
        std::optional<execution_contract::TaskScope> scope;
        std::shared_ptr<PluginReservation> reservation;
        ExecutionDone done;
        std::mutex mutex;
        bool executionSent = false;
    };

    Impl(TaskServiceOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
        , limits(options)
    {
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, shared_from_this());
    }

    void ExecuteAsync(
        execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
    )
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        auto permit = TryAcquire();
        if (!permit) {
            done(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满"));
            return;
        }
        std::shared_ptr<Call> call;
        try {
            call = std::make_shared<Call>(std::move(*permit), std::move(done));
            call->owner = shared_from_this();
            if (worker::TimePoint::clock::now() >= deadline) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
                return;
            }
            const auto selection = execution_contract::MakePluginSelection(invocation);
            auto reservation = plugins.ReserveTarget(
                selection, invocation.request.input.ByteSize(), invocation.maxResultBytes,
                invocation.expectedPluginInstanceId
            );
            if (!reservation) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件")
                );
                return;
            }
            call->reservation = std::make_shared<PluginReservation>(std::move(*reservation));
            const auto& reserved = *call->reservation;
            const auto* operation = FindPluginOperation(reserved.Target().descriptor, invocation.request.operation);
            if (!operation || invocation.callerScope) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行操作或调用封装非法"));
                return;
            }
            if (!invocation.request.scope && (operation->kind == PluginOperationKind::kWorkflow ||
                                              operation->visibility == PluginOperationVisibility::kInternal)) {
                call->Complete(
                    ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "Workflow 或内部操作必须由控制节点授权")
                );
                return;
            }
            if (invocation.request.scope) {
                const auto& scope = *invocation.request.scope;
                if (scope.nodeInstanceId != nodeInstanceId || scope.pluginInstanceId != reserved.Target().instanceId ||
                    !controlInstanceId || scope.controlInstanceId != controlInstanceId() ||
                    scope.kind != operation->kind) {
                    call->Complete(ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "执行 scope 与当前节点、插件或操作不符"
                    ));
                    return;
                }
                if (!authorize) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "节点未装配控制执行授权"));
                    return;
                }
                if (auto failure = authorize(invocation)) {
                    call->Complete(std::move(*failure));
                    return;
                }
                deadline = std::min(
                    deadline, worker::TimePoint::clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs)
                );
                // 控制确认是阻塞边界，随后再次核对当前代次和真实插件 token。
                if (scope.controlInstanceId != controlInstanceId() ||
                    !plugins.IsCurrent({reserved.Target().rpcEndpoint, reserved.Target().instanceId})) {
                    call->Complete(
                        ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "确认期间控制或插件代次已更换")
                    );
                    return;
                }
                bool registered;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    const bool compute = scope.kind == PluginOperationKind::kCompute;
                    registered = admission.State() == TaskServiceState::kRunning &&
                                 scopes.size() < limits.maxScopeRecords &&
                                 (!compute || computeInvocations < limits.maxComputeTasks) &&
                                 scopes
                                     .emplace(
                                         scope.scopeId,
                                         LocalScope{
                                             scope,
                                             {reserved.Target().rpcEndpoint, reserved.Target().instanceId},
                                             deadline,
                                             execution_contract::MakePluginSelection(invocation),
                                             invocation.request.requestId,
                                             invocation.request.input.ByteSize(),
                                             invocation.maxResultBytes
                                         }
                                     )
                                     .second;
                    if (registered) {
                        call->scope = scope;
                        auto& record = scopes.at(scope.scopeId);
                        record.reservation = call->reservation;
                        record.computeCredit = compute;
                        if (compute) {
                            ++computeInvocations;
                        }
                    }
                }
                if (!registered) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行 scope 重复或节点已关闭")
                    );
                    return;
                }
            }
            call->executionSent = true;
            plugins.ExecuteAsync(reserved.Target(), std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
                call->Complete(std::move(outcome));
            });
        } catch (const std::exception& error) {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
            if (call) {
                call->Complete(std::move(outcome));
            } else {
                done(std::move(outcome));
            }
        }
    }

    void Close()
    {
        std::vector<std::pair<worker::RuntimeToken, execution_contract::TaskScope>> cancelling;
        {
            std::lock_guard<std::mutex> lock(mutex);
            admission.BeginStop();
            for (auto& [id, record] : scopes) {
                (void)id;
                record.logicalClosed = true;
                if (record.phase != execution_contract::ExecutionPhase::kDrained) {
                    record.stopReason = ExecutionCode::kStopping;
                    cancelling.emplace_back(record.token, record.scope);
                }
            }
        }
        for (const auto& [token, scope] : cancelling) {
            if (cancel) {
                cancel(token, scope, ExecutionCode::kStopping);
            }
        }
    }

    bool Stop()
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        Close();
        std::unique_lock<std::mutex> lock(mutex);
        const bool clean = condition.wait_for(lock, limits.shutdownTimeout, [this] {
            return admission.IsDrained() && std::all_of(scopes.begin(), scopes.end(), [](const auto& entry) {
                       return entry.second.phase == execution_contract::ExecutionPhase::kDrained &&
                              entry.second.transportDrained;
                   });
        });
        if (!clean) {
            return false;
        }
        monitorStopped = true;
        condition.notify_all();
        lock.unlock();
        if (monitor.joinable()) {
            monitor.join();
        }
        if (clean) {
            lock.lock();
            admission.FinishStop();
        }
        return clean;
    }

    PluginService& plugins;
    struct LocalScope
    {
        execution_contract::TaskScope scope;
        worker::RuntimeToken token;
        worker::TimePoint deadline;
        PluginSelection selection;
        std::string requestId;
        std::size_t inputBytes;
        std::size_t maxResultBytes;
        bool executionClaimed = false;
        bool logicalClosed = false;
        bool transportDrained = false;
        bool computeCredit = false;
        execution_contract::ExecutionPhase phase = execution_contract::ExecutionPhase::kAccepted;
        std::optional<ExecutionCode> terminalCode = std::nullopt;
        std::optional<ExecutionCode> stopReason = std::nullopt;
        std::optional<execution_contract::ExecutionProgress> progress = std::nullopt;
        std::shared_ptr<PluginReservation> reservation{};
        worker::TimePoint lastChecked = worker::TimePoint::min();

        execution_contract::ExecutionState State() const
        {
            auto visiblePhase = phase;
            if (phase == execution_contract::ExecutionPhase::kDrained && !transportDrained) {
                visiblePhase = execution_contract::ExecutionPhase::kReturned;
            }
            return {scope, visiblePhase, terminalCode, stopReason, progress};
        }
    };
    void PublishState(const execution_contract::ExecutionState& state) noexcept
    {
        bool acknowledged = false;
        try {
            acknowledged = report && report(state);
        } catch (...) {
            WARNLOG("执行状态报告失败，保留准确事实等待重试");
        }
        if (acknowledged && state.phase == execution_contract::ExecutionPhase::kDrained) {
            std::lock_guard<std::mutex> lock(mutex);
            const auto current = scopes.find(state.scope.scopeId);
            if (current != scopes.end() && current->second.scope == state.scope && current->second.transportDrained) {
                scopes.erase(current);
                condition.notify_all();
            }
        }
    }
    void DrainTransport(const execution_contract::TaskScope& scope) noexcept
    {
        try {
            std::optional<execution_contract::ExecutionState> state;
            std::shared_ptr<PluginReservation> releasing;
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto found = scopes.find(scope.scopeId);
                if (found == scopes.end() || !(found->second.scope == scope)) {
                    return;
                }
                auto& record = found->second;
                record.transportDrained = true;
                if (record.phase == execution_contract::ExecutionPhase::kDrained) {
                    if (record.computeCredit) {
                        --computeInvocations;
                        record.computeCredit = false;
                    }
                    releasing = std::move(record.reservation);
                }
                state = record.State();
                condition.notify_all();
            }
            releasing.reset();
            if (state) {
                PublishState(*state);
            }
        } catch (...) {
            ERRLOG("传输尾部报告异常，实际排空事实留在账本供监视通道收敛");
        }
    }
    void Monitor()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (!monitorStopped) {
            std::vector<LocalScope> pending;
            const auto now = worker::TimePoint::clock::now();
            std::vector<LocalScope*> candidates;
            for (auto& [id, record] : scopes) {
                (void)id;
                if (record.lastChecked + std::chrono::milliseconds(20) <= now) {
                    candidates.push_back(&record);
                }
            }
            const auto count = std::min<std::size_t>(64, candidates.size());
            std::partial_sort(
                candidates.begin(), candidates.begin() + count, candidates.end(),
                [](const auto* left, const auto* right) {
                    if (left->lastChecked != right->lastChecked) {
                        return left->lastChecked < right->lastChecked;
                    }
                    return left->scope.scopeId < right->scope.scopeId;
                }
            );
            for (std::size_t index = 0; index < count; ++index) {
                candidates[index]->lastChecked = now;
                pending.push_back(*candidates[index]);
            }
            lock.unlock();
            for (auto& record : pending) {
                if (record.stopReason && record.phase != execution_contract::ExecutionPhase::kDrained && cancel) {
                    cancel(record.token, record.scope, *record.stopReason);
                }
                if (record.phase != execution_contract::ExecutionPhase::kDrained && query &&
                    plugins.IsCurrent(record.token)) {
                    const auto observed = query(record.token, record.scope);
                    if (observed) {
                        lock.lock();
                        const auto current = scopes.find(record.scope.scopeId);
                        if (current != scopes.end() && current->second.scope == observed->scope) {
                            current->second.phase = std::max(current->second.phase, observed->phase);
                            if (observed->progress && execution_contract::IsNewerExecutionProgress(
                                                          *observed->progress, current->second.progress
                                                      )) {
                                current->second.progress = observed->progress;
                            }
                            if (!current->second.terminalCode) {
                                current->second.terminalCode = observed->terminalCode;
                            }
                            record = current->second;
                        }
                        lock.unlock();
                    }
                }
                auto state = record.State();
                if (state.phase == execution_contract::ExecutionPhase::kDrained) {
                    std::shared_ptr<PluginReservation> releasing;
                    lock.lock();
                    const auto current = scopes.find(state.scope.scopeId);
                    if (current != scopes.end() && current->second.scope == state.scope &&
                        current->second.transportDrained) {
                        if (current->second.computeCredit) {
                            --computeInvocations;
                            current->second.computeCredit = false;
                        }
                        releasing = std::move(current->second.reservation);
                    }
                    lock.unlock();
                }
                const bool delivered = report && report(state);
                if (delivered && state.phase == execution_contract::ExecutionPhase::kDrained) {
                    std::shared_ptr<PluginReservation> releasing;
                    lock.lock();
                    const auto current = scopes.find(state.scope.scopeId);
                    if (current != scopes.end() && current->second.scope == state.scope &&
                        current->second.transportDrained) {
                        releasing = std::move(current->second.reservation);
                        scopes.erase(current);
                        condition.notify_all();
                    }
                    lock.unlock();
                }
            }
            lock.lock();
            condition.wait_for(lock, std::chrono::milliseconds(10));
        }
    }
    std::string nodeInstanceId;
    std::function<std::string()> controlInstanceId;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::unordered_map<std::string, LocalScope> scopes;
    mutable std::mutex mutex;
    std::condition_variable condition;
    TaskAdmission admission;
    TaskServiceOptions limits;
    std::size_t computeInvocations = 0;
    ExecutionQueryPort query;
    ExecutionCancelPort cancel;
    ExecutionReportPort report;
    std::thread monitor;
    bool monitorStopped = false;
    std::mutex stopMutex;
};

TaskService::TaskService(TaskServiceOptions options, PluginService& plugins)
    : m_impl(std::make_shared<Impl>(std::move(options), plugins))
{
}
TaskService::~TaskService()
{
    if (!Stop()) {
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            m_impl->monitorStopped = true;
            m_impl->condition.notify_all();
        }
        if (m_impl->monitor.joinable()) {
            m_impl->monitor.join();
        }
    }
}

void TaskService::ConfigureScopes(
    std::string nodeInstanceId, std::function<std::string()> controlInstanceId,
    execution_contract::TaskExecutionAuthorizer authorize
)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != TaskServiceState::kCreated) {
        throw std::logic_error("节点 scope 装配必须先于启动");
    }
    m_impl->nodeInstanceId = std::move(nodeInstanceId);
    m_impl->controlInstanceId = std::move(controlInstanceId);
    m_impl->authorize = std::move(authorize);
}

std::optional<ExecutionOutcome> TaskService::ValidateCaller(const execution_contract::TaskScope& caller) const
{
    Impl::LocalScope binding;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->scopes.find(caller.scopeId);
        if (m_impl->admission.State() != TaskServiceState::kRunning || found == m_impl->scopes.end() ||
            !(found->second.scope == caller) || found->second.logicalClosed || found->second.stopReason ||
            caller.kind != PluginOperationKind::kWorkflow) {
            return ExecutionOutcome::Failed(
                ExecutionCode::kInvalidArgument, "本机父 scope 未登记、已关闭或不是 Workflow"
            );
        }
        binding = found->second;
    }
    if (worker::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机父执行期限已到");
    }
    if (!m_impl->controlInstanceId || caller.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父插件或控制进程代次已失效");
    }
    return std::nullopt;
}

std::optional<ExecutionOutcome> TaskService::AuthorizeExecution(
    execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
)
{
    if (!metadata.request.scope || metadata.callerScope) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行缺少唯一控制 scope");
    }
    const auto& scope = *metadata.request.scope;
    Impl::LocalScope binding;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->scopes.find(scope.scopeId);
        if (m_impl->admission.State() != TaskServiceState::kRunning || found == m_impl->scopes.end() ||
            !(found->second.scope == scope) || found->second.logicalClosed || found->second.stopReason) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行 scope 没有本机控制登记");
        }
        binding = found->second;
    }
    const auto selected = execution_contract::MakePluginSelection(metadata);
    if (selected.pluginId != binding.selection.pluginId || selected.version != binding.selection.version ||
        selected.packageDigest != binding.selection.packageDigest ||
        selected.operation != binding.selection.operation || !(selected.input == binding.selection.input) ||
        metadata.request.requestId != binding.requestId || inputBytes != binding.inputBytes ||
        metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.expectedPluginInstanceId != scope.pluginInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行合同、关联或预算与本机登记不符");
    }
    if (worker::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机执行期限已到");
    }
    if (!m_impl->controlInstanceId || scope.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行所属控制或插件实例代次已失效");
    }
    // 当前实例检查在锁外进行；领取时再核对登记未关闭，保证竞争请求只能领取一次。
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto current = m_impl->scopes.find(scope.scopeId);
    if (m_impl->admission.State() != TaskServiceState::kRunning || current == m_impl->scopes.end() ||
        !(current->second.scope == scope) || current->second.logicalClosed || current->second.stopReason ||
        current->second.executionClaimed) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 scope 已关闭或执行权已领取");
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(binding.deadline - worker::TimePoint::clock::now());
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前绑定期限已到");
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    current->second.executionClaimed = true;
    return std::nullopt;
}

bool TaskService::Start()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->admission.Start()) {
        return false;
    }
    if (m_impl->report && !m_impl->monitor.joinable()) {
        m_impl->monitorStopped = false;
        m_impl->monitor = std::thread([impl = m_impl] { impl->Monitor(); });
    }
    return true;
}

void TaskService::ConfigureLifecycle(ExecutionQueryPort query, ExecutionCancelPort cancel, ExecutionReportPort report)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != TaskServiceState::kCreated) {
        throw std::logic_error("执行状态端口必须在启动前装配");
    }
    m_impl->query = std::move(query);
    m_impl->cancel = std::move(cancel);
    m_impl->report = std::move(report);
}

bool TaskService::ReportExecutionState(execution_contract::ExecutionState state)
{
    std::shared_ptr<PluginReservation> releasing;
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->scopes.find(state.scope.scopeId);
    if (found == m_impl->scopes.end() || !(found->second.scope == state.scope)) {
        return false;
    }
    auto& record = found->second;
    record.phase = std::max(record.phase, state.phase);
    if (!record.terminalCode) {
        record.terminalCode = state.terminalCode;
    }
    if (state.progress && execution_contract::IsNewerExecutionProgress(*state.progress, record.progress)) {
        record.progress = std::move(state.progress);
    }
    record.lastChecked = worker::TimePoint::min();
    if (record.phase == execution_contract::ExecutionPhase::kDrained && record.transportDrained) {
        if (record.computeCredit) {
            --m_impl->computeInvocations;
            record.computeCredit = false;
        }
        releasing = std::move(record.reservation);
    }
    const auto visible = record.State();
    m_impl->condition.notify_all();
    lock.unlock();
    // 数据来源释放的确认覆盖这次状态传播，下一集合窗口可使用已准确归还的控制信用。
    // 失败仍保留本机事实，由监视通道重试；不在账本锁内调用控制RPC。
    releasing.reset();
    m_impl->PublishState(visible);
    return true;
}

std::optional<execution_contract::ExecutionState> TaskService::QueryExecutionState(
    const execution_contract::TaskScope& scope
) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->scopes.find(scope.scopeId);
    if (found == m_impl->scopes.end() || !(found->second.scope == scope)) {
        return std::nullopt;
    }
    return found->second.State();
}

std::vector<execution_contract::ExecutionState> TaskService::ExecutionStates() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::vector<execution_contract::ExecutionState> states;
    states.reserve(m_impl->scopes.size());
    for (const auto& [id, record] : m_impl->scopes) {
        (void)id;
        states.push_back(record.State());
    }
    return states;
}

bool TaskService::CancelExecution(const execution_contract::TaskScope& scope, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    worker::RuntimeToken token;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->scopes.find(scope.scopeId);
        if (found == m_impl->scopes.end() || !(found->second.scope == scope)) {
            return false;
        }
        auto& record = found->second;
        if (record.phase == execution_contract::ExecutionPhase::kDrained) {
            return true;
        }
        if (!record.stopReason) {
            record.stopReason = reason;
        }
        record.logicalClosed = true;
        token = record.token;
    }
    if (m_impl->cancel) {
        m_impl->cancel(token, scope, reason);
    }
    return true;
}

void TaskService::Close()
{
    m_impl->Close();
}
bool TaskService::Stop()
{
    return m_impl->Stop();
}

void TaskService::ExecuteAsync(
    execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
)
{
    const auto impl = m_impl;
    impl->ExecuteAsync(std::move(invocation), deadline, std::move(done));
}

TaskServiceState TaskService::GetState() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.State();
}
std::size_t TaskService::ActiveTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.ActiveCount();
}
std::size_t TaskService::MaxTaskCount() const
{
    return m_impl->admission.Capacity();
}
}  // namespace dcp
