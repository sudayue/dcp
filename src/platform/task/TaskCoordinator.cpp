
#include "TaskCoordinator.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "TaskTree.h"
#include "contracts/ExecutionState.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/NodeService.h"
#include "transport/TaskExecution.h"

namespace dcp {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

ExecutionOutcome AdmissionFailure(platform::TaskAdmissionFailure reason)
{
    if (reason == platform::TaskAdmissionFailure::kDeadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "根任务期限已到");
    }
    if (reason == platform::TaskAdmissionFailure::kCapacity || reason == platform::TaskAdmissionFailure::kDepth) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "任务树数量或深度容量已满");
    }
    if (reason == platform::TaskAdmissionFailure::kCancelled) {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "子调用已取消");
    }
    return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "父作用域已关闭、绑定不符或发布不在冻结依赖内");
}

void Deliver(const TaskDone& done, TaskOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (...) {
        ERRLOG("子调用完成通知异常，完成权已交付");
    }
}
void DeliverRoot(TaskDone done, ExecutionOutcome failure) noexcept
{
    Deliver(
        done,
        TaskOutcome{
            std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
        }
    );
}
}  // namespace

namespace {
timespec WallDeadline(TaskTimePoint deadline)
{
    const auto remaining = std::max(deadline - TaskTimePoint::clock::now(), TaskTimePoint::duration::zero());
    const auto due = std::chrono::system_clock::now() + remaining;
    const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(due);
    return {
        static_cast<time_t>(seconds.time_since_epoch().count()),
        static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(due - seconds).count())
    };
}
}  // namespace

struct TaskCoordinator::Impl : std::enable_shared_from_this<Impl>
{
    /** 已退出 scope 的准确绑定，只确认迟到报告，不持有任务树、预留或调用者。 */
    struct RetiredExit
    {
        std::string nodeInstanceId;
        std::string pluginInstanceId;
    };
    struct Root
    {
        struct Binding
        {
            explicit Binding(std::shared_ptr<const platform::TaskExecutionBinding> selected)
                : execution(std::move(selected))
                , retirementReceipt{execution->target.nodeInstanceId, execution->target.pluginInstanceId}
                , retirementTaskId(execution->assignment.binding.taskId)
            {
            }
            void RetainCall(
                const std::shared_ptr<Call>& call, std::shared_ptr<NodeReservation> reservation, bool compute
            )
            {
                m_call = call;
                m_reservation = std::move(reservation);
                m_computeCredit = compute;
            }
            void RecordExecutionExit()
            {
                m_executionExited = true;
                m_observedPhase = execution_contract::ExecutionPhase::kDrained;
            }
            void RecordTransportDrain() { m_transportDrained = true; }
            void RequestCancel(ExecutionCode reason)
            {
                if (!m_stopReason) {
                    m_stopReason = reason;
                }
            }
            void Observe(const execution_contract::ExecutionState& state)
            {
                if (!m_executionExited &&
                    (!m_observedPhase || m_observedPhase == execution_contract::ExecutionPhase::kAccepted ||
                     state.phase == execution_contract::ExecutionPhase::kDrained)) {
                    m_observedPhase = state.phase;
                }
                if (state.progress && execution_contract::IsNewerProgressRevision(*state.progress, m_progress)) {
                    m_progress = state.progress;
                }
            }
            bool ExecutionExited() const { return m_executionExited; }
            std::optional<execution_contract::ExecutionPhase> ObservedPhase() const { return m_observedPhase; }
            std::optional<ExecutionCode> StopReason() const { return m_stopReason; }
            const std::optional<execution_contract::ExecutionProgress>& Progress() const { return m_progress; }
            std::shared_ptr<Call> BorrowCall() const { return m_call.lock(); }
            bool ReleaseComputeCredit()
            {
                if (IsDrained() && m_computeCredit) {
                    m_computeCredit = false;
                    return true;
                }
                return false;
            }
            std::shared_ptr<NodeReservation> TakeReleasedReservation()
            {
                if (IsDrained()) {
                    return std::move(m_reservation);
                }
                return {};
            }

            std::shared_ptr<const platform::TaskExecutionBinding> execution;
            // 预先分配的退出回执，只在无分配回收路径移动，不参与绑定或授权判断。
            RetiredExit retirementReceipt;
            std::string retirementTaskId;

        private:
            bool IsDrained() const { return m_executionExited && m_transportDrained; }
            bool m_executionExited = false;
            bool m_transportDrained = false;
            bool m_computeCredit = false;
            std::weak_ptr<Call> m_call;
            std::optional<ExecutionCode> m_stopReason;
            std::shared_ptr<NodeReservation> m_reservation;
            std::optional<execution_contract::ExecutionProgress> m_progress;
            std::optional<execution_contract::ExecutionPhase> m_observedPhase;
        };
        platform::TaskTree tree;
        const RootSelection selected;
        std::unordered_map<std::string, Binding> destinations;
        std::size_t activeCalls = 0;
        bool finished = false;

        Root(const std::string& id, const RootTaskAdmission& admission)
            : tree(
                  {id,
                   admission.requestId,
                   admission.selected.selection.release,
                   {admission.selected.operation.name, admission.selected.operation.kind},
                   admission.deadline},
                  admission.selected.releases
              )
            , selected(admission.selected)
        {
        }

        std::optional<ExecutionOutcome> ValidateParent(const std::string& caller, TaskTimePoint now) const
        {
            if (auto failure = tree.ValidateCaller(caller, now)) {
                return AdmissionFailure(*failure);
            }
            return ValidateParentDestination(caller, now);
        }
        std::optional<ExecutionOutcome> ValidateChildCall(
            const std::string& caller, const std::string& requestId, TaskTimePoint now
        ) const
        {
            if (auto failure = tree.ValidateChildCall(caller, requestId, now)) {
                return AdmissionFailure(*failure);
            }
            return ValidateParentDestination(caller, now);
        }
        std::optional<ExecutionOutcome> ValidateParentDestination(const std::string& caller, TaskTimePoint now) const
        {
            const auto bound = destinations.find(caller);
            if (bound == destinations.end()) {
                return ExecutionOutcome::Failed(ExecutionCode::kInternal, "父任务缺少已绑定目的地");
            }
            if (now >= tree.Find(caller)->deadline) {
                return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "父任务的较短期限已到");
            }
            return std::nullopt;
        }
    };

    Impl(std::string id, NodeService& service, TaskExecutionPort port, TaskCoordinatorOptions limits)
        : controlInstanceId(std::move(id))
        , nodes(service)
        , execution(std::move(port))
        , options(limits)
    {
        if (!IsValidUuid(controlInstanceId) || !execution || options.maxRootTrees == 0 || options.maxTaskRecords == 0) {
            throw std::invalid_argument("任务控制实例、派发端口或容量无效");
        }
        // 最近退出确认窗口上限复用任务记录容量，独立于活动树信用；不是无限历史。
        // 退役可以发生在 Call 析构；槽位在启动边界分配，之后只移动已有身份字符串。
        retiredExitOrder.resize(options.maxTaskRecords);
    }

    void ExecuteBound(const std::shared_ptr<Call>& call, payload::Payload input);

    std::shared_ptr<Root> ActiveRoot(const std::string& taskId) const
    {
        const auto found = taskRoots.find(taskId);
        if (found == taskRoots.end()) {
            return {};
        }
        const auto* active = std::get_if<std::weak_ptr<Root>>(&found->second);
        return active ? active->lock() : std::shared_ptr<Root>{};
    }

    void ReclaimRoot(Root& root)
    {
        const auto owned = roots.find(root.tree.RootTaskId());
        if (owned == roots.end() || owned->second.get() != &root) {
            return;
        }
        if (!root.finished || root.activeCalls != 0 ||
            std::any_of(root.destinations.begin(), root.destinations.end(), [](const auto& entry) {
                return !entry.second.ExecutionExited();
            })) {
            return;
        }
        taskRecords -= root.tree.CreatedTasks();
        for (auto task = root.tree.Begin(); task != root.tree.End(); ++task) {
            const auto binding = root.destinations.find(task->TaskId());
            if (binding == root.destinations.end()) {
                taskRoots.erase(task->TaskId());
                continue;
            }
            const auto indexed = taskRoots.find(task->TaskId());
            if (indexed == taskRoots.end()) {
                continue;
            }
            auto& oldest = retiredExitOrder[nextRetiredExit];
            if (!oldest.empty()) {
                // 淘汰后按未知 scope 拒绝；旧确认不能授权或修改之后的活动任务。
                taskRoots.erase(oldest);
            }
            // 同一索引节点从活动借用变成已确认退出；不在 noexcept 析构路径新建 map 节点。
            indexed->second.emplace<RetiredExit>(std::move(binding->second.retirementReceipt));
            oldest = std::move(binding->second.retirementTaskId);
            nextRetiredExit = (nextRetiredExit + 1) % retiredExitOrder.size();
        }
        roots.erase(owned);
        condition.notify_all();
    }

    std::shared_ptr<NodeReservation> ReleaseCompute(Root::Binding& binding)
    {
        if (binding.ReleaseComputeCredit()) {
            --computeInvocations;
            condition.notify_all();
        }
        return binding.TakeReleasedReservation();
    }

    // 调用方持有账本锁并完成各自准入；子任务身份来自已接纳结果，缺失时绑定根任务。
    // taskId、预留和计数作为同一次接管安装，之后由 Call 的真实尾部与退出报告共同归还。
    void BindCall(
        const std::shared_ptr<Call>& call, const PluginOperation& operation,
        const platform::ChildTaskAdmission* child = nullptr
    );

    bool RequestCancellation(const NodeDispatchTarget& target, const std::string& taskId, ExecutionCode reason) noexcept
    {
        if (!cancel) {
            return false;
        }
        try {
            return cancel(target, taskId, reason);
        } catch (...) {
            WARNLOG("准确节点取消端口异常，保留执行未退出事实");
            return false;
        }
    }

    std::string controlInstanceId;
    NodeService& nodes;
    TaskExecutionPort execution;
    TaskCoordinatorOptions options;
    bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    std::unordered_map<std::string, std::shared_ptr<Root>> roots;
    std::unordered_map<std::string, std::variant<std::weak_ptr<Root>, RetiredExit>> taskRoots;
    std::vector<std::string> retiredExitOrder;
    std::size_t nextRetiredExit = 0;
    std::size_t taskRecords = 0;
    std::size_t preparingChildren = 0;
    std::size_t computeInvocations = 0;
    ExecutionCancelPort cancel;
    bool closed = false;
};

struct TaskCoordinator::Call
{
    std::shared_ptr<Impl> owner;
    std::shared_ptr<Impl::Root> root;
    std::shared_ptr<const platform::TaskExecutionBinding> binding;
    std::shared_ptr<NodeReservation> reservation;
    std::mutex mutex;
    // 只保存一份根完成函数；调用方拥有的共享完成对象覆盖结果写入与真实传输尾部。
    std::optional<const TaskDone> rootCompletion;
    TaskPayloadReceiverFactory receiveResult;
    std::size_t inputSize = 0;  ///< 仅子任务建流使用的正文长度缓存，不参与控制授权。
    TaskTimePoint deadline;
    bool ownsCall = false;
    bool notified = false;
    bool forwarded = false;

    explicit Call(std::shared_ptr<Impl> service)
        : owner(std::move(service))
    {
    }
    // Call 分配成功后无异常移动接管，根完成捕获只保存一份。
    Call(std::shared_ptr<Impl> service, TaskDone& completion)
        : owner(std::move(service))
        , rootCompletion(std::in_place, std::move(completion))
    {
    }
    const execution_contract::ExecutionAssignment& Metadata() const noexcept { return binding->assignment; }
    const NodeDispatchTarget& Target() const noexcept { return binding->target; }
    const std::string& TaskId() const noexcept { return Metadata().binding.taskId; }
    ~Call()
    {
        reservation.reset();
        std::shared_ptr<NodeReservation> releasing;
        if (ownsCall) {
            {
                std::lock_guard<bthread::Mutex> lock(owner->mutex);
                --root->activeCalls;
                const auto binding = root->destinations.find(TaskId());
                if (binding != root->destinations.end()) {
                    if (!forwarded) {
                        root->tree.CloseTask(TaskId());
                        binding->second.RecordExecutionExit();
                    }
                    binding->second.RecordTransportDrain();
                    releasing = owner->ReleaseCompute(binding->second);
                }
                owner->ReclaimRoot(*root);
            }
            releasing.reset();
        }
        // 根完成捕获按成员逆序自然释放，晚于接收工厂及以上账本/预留清理；
        // 其中的执行凭证不能提前唤醒 JobService::Stop。
    }
    bool MarkForwarded()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (forwarded || notified) {
            return false;
        }
        forwarded = true;
        return true;
    }
    bool WasForwarded()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return forwarded;
    }

    void Fail(ExecutionOutcome result)
    {
        auto failure = std::get<execution_contract::ExecutionFailure>(std::move(result.value));
        if (rootCompletion) {
            Complete(TaskOutcome{std::move(failure), std::move(result.message)});
        } else {
            Complete(TaskReport{std::move(failure), std::move(result.message)});
        }
    }
    void Complete(TaskOutcome result) { CompleteResult(std::move(result)); }
    void Complete(TaskReport result) { CompleteResult(std::move(result)); }
    template <typename TResult>
    void CompleteResult(TResult result)
    {
        const TaskDone* completion = nullptr;
        bool claimed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!forwarded && !result.IsSucceeded() && !result.ExecutionMayContinue()) {
                result.ConfirmNotStarted();
            }
            if (!notified) {
                notified = true;
                claimed = true;
                if constexpr (std::is_same_v<TResult, TaskOutcome>) {
                    if (rootCompletion) {
                        completion = &*rootCompletion;
                    }
                }
            }
        }
        if (ownsCall) {
            std::lock_guard<bthread::Mutex> lock(owner->mutex);
            root->tree.CloseTask(TaskId());
            if (result.IsSucceeded()) {
                const auto binding = root->destinations.find(TaskId());
                if (binding != root->destinations.end()) {
                    binding->second.Observe({TaskId(), execution_contract::ExecutionPhase::kReturned, {}, {}, {}});
                }
            }
            owner->condition.notify_all();
            if (result.WasNotStarted()) {
                const auto binding = root->destinations.find(TaskId());
                if (binding != root->destinations.end()) {
                    binding->second.RecordExecutionExit();
                }
            }
        }
        if (!claimed) {
            return;
        }
        // 完成捕获仍由 Call 保留到真实传输尾部；迟到的未启动证明只更新退出事实。
        if (ownsCall &&
            (result.Code() == ExecutionCode::kTransportFailure || result.Code() == ExecutionCode::kInstanceMismatch)) {
            try {
                owner->nodes.InvalidateSession(Target());
            } catch (...) {
                ERRLOG("节点失效通知异常，继续交付任务结果");
            }
        }
        if constexpr (std::is_same_v<TResult, TaskOutcome>) {
            if (completion) {
                Deliver(*completion, std::move(result));
            }
        }
    }
};

void TaskCoordinator::Impl::ExecuteBound(const std::shared_ptr<Call>& call, payload::Payload input)
{
    auto target = call->Target();
    if (!call->MarkForwarded()) {
        return;
    }
    BoundExecution executionInput{call->Metadata(), std::move(input), call->deadline};
    execution(std::move(target), std::move(executionInput), call->receiveResult, [call](TaskOutcome result) {
        call->Complete(std::move(result));
    });
}

void TaskCoordinator::Impl::BindCall(
    const std::shared_ptr<Call>& call, const PluginOperation& operation, const platform::ChildTaskAdmission* child
)
{
    auto& root = *call->root;
    const auto target = call->reservation->Target();
    const std::string taskId = child ? child->taskId : root.tree.RootTaskId();
    const auto task = root.tree.Find(taskId);
    if (task == root.tree.End() || task->Release() != target.release || task->OperationName() != operation.name ||
        task->OperationKind() != operation.kind || !(target.operation.operation == operation)) {
        throw std::runtime_error("选择的发布和操作与已准入任务不符");
    }
    auto execution = std::make_shared<const platform::TaskExecutionBinding>(platform::TaskExecutionBinding{
        {{target.release, operation.name},
         {taskId, root.tree.RootTaskId(), controlInstanceId, target.nodeInstanceId, target.pluginInstanceId},
         task->RequestId()},
        target
    });
    call->binding = execution;
    call->deadline = task->deadline;
    Root::Binding attachment(execution);
    attachment.RetainCall(call, call->reservation, operation.kind == PluginOperationKind::kCompute);
    const auto [installed, inserted] = root.destinations.emplace(taskId, std::move(attachment));
    if (!inserted) {
        throw std::runtime_error("任务已经持有执行资源");
    }
    try {
        if (!root.tree.BindExecution(std::move(execution))) {
            throw std::runtime_error("无法绑定已选择的任务目的地");
        }
    } catch (...) {
        root.destinations.erase(installed);
        throw;
    }
    if (operation.kind == PluginOperationKind::kCompute) {
        ++computeInvocations;
    }
    ++root.activeCalls;
    call->ownsCall = true;
}

TaskCoordinator::TaskCoordinator(
    std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution, TaskCoordinatorOptions options
)
    : m_impl(std::make_shared<Impl>(std::move(controlInstanceId), nodes, std::move(execution), options))
{
}

TaskCoordinator::~TaskCoordinator() = default;

std::optional<ExecutionOutcome> TaskCoordinator::AdmitRoot(
    const std::string& rootTaskId, const RootTaskAdmission& admission
)
{
    const auto& frozen = *admission.selected.releases;
    const auto release = frozen.find(admission.selected.selection.release.pluginId);
    if (release == frozen.end() || release->second != admission.selected.selection.release) {
        return ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "根调用不属于准备时冻结的最高在线发布");
    }
    const auto& selection = admission.selected.selection;
    // 结果空间预留与任务树冻结之间目录可能变化，仍通过精确索引复核，不复制全目录。
    const auto nodeAdmission = m_impl->nodes.CheckAdmission(selection, admission.inputSize);
    const auto* operation = std::get_if<PluginOperation>(&nodeAdmission);
    if (!operation || !(*operation == admission.selected.operation)) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务输入容量或操作合同发生变化");
    }
    auto root = std::make_shared<Impl::Root>(rootTaskId, admission);
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->closed || m_impl->roots.size() >= m_impl->options.maxRootTrees ||
        m_impl->taskRecords + m_impl->preparingChildren >= m_impl->options.maxTaskRecords ||
        m_impl->taskRoots.count(rootTaskId) != 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务树准入已关闭或容量已满");
    }
    const bool rootInserted = m_impl->roots.emplace(rootTaskId, std::move(root)).second;
    if (!rootInserted) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务树准入已关闭或容量已满");
    }
    ++m_impl->taskRecords;
    try {
        m_impl->taskRoots.emplace(rootTaskId, m_impl->roots.at(rootTaskId));
    } catch (...) {
        m_impl->roots.erase(rootTaskId);
        --m_impl->taskRecords;
        throw;
    }
    return std::nullopt;
}

void TaskCoordinator::FinishRoot(const std::string& rootTaskId)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(rootTaskId);
    if (found != m_impl->roots.end()) {
        found->second->tree.Close();
        const auto root = found->second;
        root->finished = true;
        m_impl->ReclaimRoot(*root);
    }
}

TaskCoordinatorSnapshot TaskCoordinator::Snapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    TaskCoordinatorSnapshot result;
    result.rootTrees = m_impl->roots.size();
    result.taskRecords = m_impl->taskRecords;
    result.computeInvocations = m_impl->computeInvocations;
    for (const auto& [id, root] : m_impl->roots) {
        (void)id;
        result.activeCalls += root->activeCalls;
        for (const auto& [taskId, binding] : root->destinations) {
            static_cast<void>(taskId);
            if (!binding.ExecutionExited()) {
                ++result.awaitingExecutionExit;
                if (!binding.ObservedPhase()) {
                    ++result.unknownExecutions;
                } else if (binding.ObservedPhase() == execution_contract::ExecutionPhase::kReturned) {
                    ++result.returnedExecutions;
                }
                if (binding.StopReason()) {
                    ++result.cancellingExecutions;
                }
            }
        }
    }
    return result;
}

bool TaskCoordinator::WaitDrained(std::chrono::milliseconds timeout)
{
    return WaitDrainedUntil(TaskTimePoint::clock::now() + timeout);
}

bool TaskCoordinator::WaitDrainedUntil(TaskTimePoint deadline)
{
    std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
    while (!m_impl->roots.empty() || m_impl->preparingChildren != 0) {
        if (TaskTimePoint::clock::now() >= deadline) {
            return false;
        }
        m_impl->condition.wait_until(lock, WallDeadline(deadline));
    }
    return true;
}

std::optional<execution_contract::ExecutionProgress> TaskCoordinator::RootProgress(const std::string& rootTaskId) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(rootTaskId);
    if (found == m_impl->roots.end()) {
        return std::nullopt;
    }
    const auto binding = found->second->destinations.find(rootTaskId);
    if (binding == found->second->destinations.end()) {
        return std::nullopt;
    }
    return binding->second.Progress();
}

void TaskCoordinator::ConfigureLifecycle(ExecutionCancelPort cancel)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (!m_impl->roots.empty()) {
        throw std::logic_error("执行取消端口必须在根准入前装配");
    }
    m_impl->cancel = std::move(cancel);
}

bool TaskCoordinator::ReportExecutionState(
    const execution_contract::ExecutionState& state, const std::string& reporterInstanceId
)
{
    NodeDispatchTarget target;
    std::optional<ExecutionCode> reason;
    std::shared_ptr<NodeReservation> releasing;
    std::string rejectedReport;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto indexed = m_impl->taskRoots.find(state.taskId);
        if (indexed == m_impl->taskRoots.end()) {
            rejectedReport = "任务索引不存在";
        } else if (const auto* retired = std::get_if<Impl::RetiredExit>(&indexed->second)) {
            // 组合服务可在节点回收执行记录后把插件的迟到报告直接路由到控制端；两种来源都须精确匹配。
            if (state.phase == execution_contract::ExecutionPhase::kDrained && !reporterInstanceId.empty() &&
                (retired->nodeInstanceId == reporterInstanceId || retired->pluginInstanceId == reporterInstanceId)) {
                return true;
            }
            rejectedReport = "已回收任务身份不匹配：expected_node=" + retired->nodeInstanceId +
                             " expected_plugin=" + retired->pluginInstanceId;
        } else {
            const auto root = std::get<std::weak_ptr<Impl::Root>>(indexed->second).lock();
            if (!root) {
                rejectedReport = "任务根已释放";
            } else {
                const auto binding = root->destinations.find(state.taskId);
                if (binding == root->destinations.end()) {
                    rejectedReport = "任务目标绑定不存在";
                } else if (binding->second.execution->assignment.binding.taskId != state.taskId ||
                           (!reporterInstanceId.empty() &&
                            binding->second.execution->target.nodeInstanceId != reporterInstanceId)) {
                    rejectedReport =
                        "任务目标身份不匹配：expected_node=" + binding->second.execution->target.nodeInstanceId;
                } else {
                    target = binding->second.execution->target;
                    binding->second.Observe(state);
                    reason = binding->second.StopReason();
                    if (state.phase == execution_contract::ExecutionPhase::kDrained) {
                        // 观察到真实退出、退出账本和信用交还在同一同步边界内维护，避免两次加锁间的半更新状态。
                        binding->second.RecordExecutionExit();
                        releasing = m_impl->ReleaseCompute(binding->second);
                        m_impl->ReclaimRoot(*root);
                    }
                }
            }
        }
    }
    if (!rejectedReport.empty()) {
        WARNLOG(
            "拒绝执行退出报告：task_id=%s phase=%d reason=%s", state.taskId.c_str(), static_cast<int>(state.phase),
            rejectedReport.c_str()
        );
        return false;
    }
    releasing.reset();
    if (state.phase == execution_contract::ExecutionPhase::kDrained) {
        return true;
    }
    // 取消可能早于节点登记到达；后续准确状态报告再次传播，不重放执行。
    if (reason) {
        m_impl->RequestCancellation(target, state.taskId, *reason);
    }
    return true;
}

bool TaskCoordinator::CancelRoot(const std::string& rootTaskId, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    std::vector<std::shared_ptr<Call>> calls;
    std::vector<std::pair<NodeDispatchTarget, std::string>> targets;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->roots.find(rootTaskId);
        if (found == m_impl->roots.end()) {
            return false;
        }
        const auto root = found->second;
        root->tree.Close();
        root->finished = true;
        m_impl->condition.notify_all();
        for (auto& [id, binding] : root->destinations) {
            (void)id;
            if (!binding.ExecutionExited()) {
                binding.RequestCancel(reason);
                targets.emplace_back(binding.execution->target, binding.execution->assignment.binding.taskId);
                if (auto call = binding.BorrowCall()) {
                    calls.push_back(std::move(call));
                }
            }
        }
        m_impl->ReclaimRoot(*root);
    }
    for (const auto& call : calls) {
        const bool executionMayContinue = true;
        call->Fail(ExecutionOutcome::Failed(reason, "根任务树已终止", {}, std::nullopt, executionMayContinue));
    }
    for (const auto& [target, taskId] : targets) {
        m_impl->RequestCancellation(target, taskId, reason);
    }
    return true;
}

bool TaskCoordinator::CancelChild(
    const std::string& caller, const std::string& requestId, const std::string& requesterInstanceId,
    const std::string& callerPluginInstanceId
)
{
    std::vector<std::pair<NodeDispatchTarget, std::string>> targets;
    std::vector<std::shared_ptr<Call>> calls;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto activeRoot = m_impl->ActiveRoot(caller);
        if (!activeRoot || activeRoot->ValidateParent(caller, TaskTimePoint::clock::now())) {
            return false;
        }
        auto& root = *activeRoot;
        const auto& parent = root.destinations.at(caller);
        if (!requesterInstanceId.empty() && (parent.execution->target.nodeInstanceId != requesterInstanceId ||
                                             parent.execution->target.pluginInstanceId != callerPluginInstanceId)) {
            return false;
        }
        const auto cancelled = root.tree.CancelChildCalls(caller, requestId, TaskTimePoint::clock::now());
        const auto* pending = std::get_if<std::vector<std::string>>(&cancelled);
        if (!pending) {
            return false;
        }
        // 尚未绑定的准备请求也按父任务/requestId 取消，必须唤醒其容量等待。
        m_impl->condition.notify_all();
        for (const auto& id : *pending) {
            const auto foundBinding = root.destinations.find(id);
            if (foundBinding == root.destinations.end()) {
                continue;
            }
            auto& binding = foundBinding->second;
            if (!binding.ExecutionExited()) {
                binding.RequestCancel(ExecutionCode::kCancelled);
                targets.emplace_back(binding.execution->target, binding.execution->assignment.binding.taskId);
                if (auto call = binding.BorrowCall()) {
                    calls.push_back(std::move(call));
                }
            }
        }
    }
    for (const auto& call : calls) {
        const bool executionMayContinue = true;
        call->Fail(ExecutionOutcome::Failed(
            ExecutionCode::kCancelled, "子调用树已取消", {}, std::nullopt, executionMayContinue
        ));
    }
    for (const auto& [target, taskId] : targets) {
        m_impl->RequestCancellation(target, taskId, ExecutionCode::kCancelled);
    }
    return true;
}

std::optional<ExecutionOutcome> TaskCoordinator::ConfirmTaskBinding(
    const execution_contract::ExecutionAssignment& metadata, TaskTimePoint& deadline
) const
{
    if (metadata.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto& taskId = metadata.binding.taskId;
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto activeRoot = m_impl->ActiveRoot(taskId);
    if (m_impl->closed || !activeRoot || metadata.binding.controlInstanceId != m_impl->controlInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 taskId 未由当前控制任务树绑定");
    }
    auto& root = *activeRoot;
    if (auto failure = root.tree.ValidateExecution(
            taskId, metadata.selection.release, {metadata.selection.operation, root.tree.Find(taskId)->OperationKind()},
            TaskTimePoint::clock::now()
        )) {
        return AdmissionFailure(*failure);
    }
    const auto binding = root.tree.Find(taskId)->Binding();
    const auto& expected = binding->assignment;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        root.tree.Find(taskId)->deadline - TaskTimePoint::clock::now()
    );
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "该任务的绑定期限已到");
    }
    if (expected.requestId != metadata.requestId || metadata.binding.rootTaskId != expected.binding.rootTaskId ||
        metadata.binding.nodeInstanceId != expected.binding.nodeInstanceId ||
        metadata.binding.pluginInstanceId != expected.binding.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding->target.endpoint, binding->target.nodeInstanceId})) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行关联或节点代次与控制绑定不符");
    }
    deadline = std::min(deadline, root.tree.Find(taskId)->deadline);
    return std::nullopt;
}

bool TaskCoordinator::TryExecuteRoot(
    const std::string& rootTaskId, payload::Payload& input, RootExecutionCallbacks callbacks
)
{
    std::shared_ptr<Call> call;
    const auto fail = [&](std::string message) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInternal, std::move(message), {}, std::nullopt, call && call->WasForwarded()
        );
        if (call) {
            call->Fail(std::move(failure));
        } else {
            failure.ConfirmNotStarted();
            DeliverRoot(std::move(callbacks.done), std::move(failure));
        }
    };
    try {
        std::shared_ptr<Impl::Root> root;
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            root = m_impl->ActiveRoot(rootTaskId);
            if (m_impl->closed || !root) {
                throw std::runtime_error("根任务已关闭或没有控制准入");
            }
            const auto rootTask = root->tree.Find(rootTaskId);
            if (rootTask->callsClosed || rootTask->deadline <= TaskTimePoint::clock::now()) {
                throw std::runtime_error("待调度根任务已关闭或期限已到");
            }
        }
        const auto& selected = root->selected;
        auto reserved = m_impl->nodes.ReserveNode(selected.selection, input.ByteSize());
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            if (*failure != ReserveFailure::kNotFound) {
                return false;
            }
            DeliverRoot(
                std::move(callbacks.done),
                ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "根任务冻结发布已不可用")
            );
            return true;
        }
        auto reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        // MarkRunning 与目录预留属于同一次派发尝试；失败不移动正文，也不进入执行端口。
        if (callbacks.onDispatch && !callbacks.onDispatch()) {
            DeliverRoot(
                std::move(callbacks.done), ExecutionOutcome::Rejected(ExecutionCode::kCancelled, "根任务在派发前已终结")
            );
            return true;
        }
        call = std::make_shared<Call>(m_impl, callbacks.done);
        call->receiveResult = std::move(callbacks.receiveResult);
        call->root = std::move(root);
        call->reservation = std::move(reservation);
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            const auto rootTask = call->root->tree.Find(rootTaskId);
            if (m_impl->closed || rootTask == call->root->tree.End() || rootTask->callsClosed ||
                rootTask->deadline <= TaskTimePoint::clock::now()) {
                throw std::runtime_error("根任务在预留期间关闭或期限已到");
            }
            m_impl->BindCall(call, selected.operation);
        }
        m_impl->ExecuteBound(call, std::move(input));
    } catch (const std::exception& error) {
        fail("根任务绑定或派发异常：" + std::string(error.what()));
    } catch (...) {
        fail("根任务绑定或派发发生未知异常");
    }
    return true;
}
void TaskCoordinator::NotifyCapacityChanged()
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    m_impl->condition.notify_all();
}

TaskCoordinator::Task::Task(std::shared_ptr<Call> call)
    : m_call(std::move(call))
{
}
TaskCoordinator::Task::~Task() = default;
const NodeDispatchTarget& TaskCoordinator::Task::Target() const noexcept
{
    return m_call->Target();
}
const execution_contract::ExecutionAssignment& TaskCoordinator::Task::Metadata() const noexcept
{
    return m_call->Metadata();
}
TaskTimePoint TaskCoordinator::Task::Deadline() const noexcept
{
    return m_call->deadline;
}
TaskStreamContract TaskCoordinator::Task::Contract() const
{
    const auto& target = m_call->Target();
    const auto& selected = m_call->Metadata().selection;
    const auto& capability = target.operation;
    // Task 只能由目录成功预留创建；操作和能力在同一次选择中已经核对并冻结。
    return {
        {m_call->Metadata().requestId, m_call->inputSize, capability.maxInputBytes, capability.maxResultBytes,
         m_call->deadline},
        selected,
        capability.operation.inputEncoding,
        capability.operation.outputEncoding,
        target.pluginInstanceId
    };
}
bool TaskCoordinator::Task::Begin()
{
    return m_call->MarkForwarded();
}
void TaskCoordinator::Task::Complete(TaskReport report)
{
    m_call->Complete(std::move(report));
}
void TaskCoordinator::Task::ObserveReturned()
{
    const auto& call = m_call;
    std::lock_guard<bthread::Mutex> lock(call->owner->mutex);
    if (!call->ownsCall) {
        return;
    }
    const auto binding = call->root->destinations.find(call->TaskId());
    if (binding != call->root->destinations.end()) {
        binding->second.Observe({call->TaskId(), execution_contract::ExecutionPhase::kReturned, {}, {}, {}});
        call->owner->condition.notify_all();
    }
}
std::optional<ExecutionOutcome> TaskCoordinator::PrepareChildTaskRecord(
    const std::shared_ptr<Task>& task, dcp::TaskStreamChildRequest metadata
)
{
    const auto& call = task->m_call;
    auto deadline = metadata.request.deadline;
    try {
        if (!metadata.controlInstanceId.empty() && metadata.controlInstanceId != m_impl->controlInstanceId) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "父任务所属控制代次已失效");
        }
        const auto inputSize = metadata.request.inputSize;
        if (!inputSize) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子任务缺少完整输入长度");
        }
        const auto& callerTaskId = metadata.caller.taskId;
        if (callerTaskId.empty()) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用必须只携带父作用域");
        }
        const auto caller = callerTaskId;
        std::shared_ptr<Impl::Root> root;
        NodeDispatchTarget parentTarget;
        PluginSelection selected;
        std::optional<ExecutionOutcome> parentFailure;
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            root = m_impl->ActiveRoot(caller);
            if (m_impl->closed || !root) {
                throw std::invalid_argument("根任务树已关闭");
            }
            const auto now = TaskTimePoint::clock::now();
            parentFailure = root->ValidateChildCall(caller, metadata.request.requestId, now);
            if (!parentFailure) {
                if (m_impl->taskRecords + m_impl->preparingChildren >= m_impl->options.maxTaskRecords) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "全局任务记录容量已满");
                }
            }
            if (!parentFailure) {
                const auto& parent = root->destinations.at(caller);
                parentTarget = parent.execution->target;
                const auto* frozen = root->tree.FrozenRelease(metadata.operation.pluginId);
                if (!frozen) {
                    parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "目标不在根接纳的冻结发布中");
                } else {
                    selected = {*frozen, metadata.operation.operation};
                }
                if (metadata.caller.nodeInstanceId != parentTarget.nodeInstanceId ||
                    metadata.caller.pluginInstanceId != parentTarget.pluginInstanceId) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父调用实例与绑定不符");
                }
                deadline = std::min(deadline, root->tree.Find(caller)->deadline);
            }
        }
        if (parentFailure) {
            return parentFailure;
        }
        if (!m_impl->nodes.IsCurrent({parentTarget.endpoint, parentTarget.nodeInstanceId})) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "父执行节点代次已失效");
        }
        struct Preparation
        {
            std::shared_ptr<Impl> owner;
            explicit Preparation(std::shared_ptr<Impl> value)
                : owner(std::move(value))
            {
                std::lock_guard<bthread::Mutex> lock(owner->mutex);
                if (owner->taskRecords + owner->preparingChildren >= owner->options.maxTaskRecords) {
                    throw std::runtime_error("待准备子调用记录容量已满");
                }
                ++owner->preparingChildren;
            }
            ~Preparation()
            {
                std::lock_guard<bthread::Mutex> lock(owner->mutex);
                --owner->preparingChildren;
                owner->condition.notify_all();
            }
        } preparation(m_impl);
        ReserveResult reserved{ReserveFailure::kUnavailable};
        {
            std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
            for (;;) {
                parentFailure =
                    root->ValidateChildCall(caller, metadata.request.requestId, TaskTimePoint::clock::now());
                if (!parentFailure && m_impl->closed) {
                    parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kStopping, "子任务准备期间控制端关闭");
                }
                if (!parentFailure && TaskTimePoint::clock::now() >= deadline) {
                    parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "子任务等待计算槽时期限已到");
                }
                if (!parentFailure && !m_impl->nodes.IsCurrent({parentTarget.endpoint, parentTarget.nodeInstanceId})) {
                    parentFailure =
                        ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "等待期间父执行节点代次已失效");
                }
                if (parentFailure) {
                    break;
                }
                reserved = m_impl->nodes.ReserveNode(selected, *inputSize);
                const auto* failure = std::get_if<ReserveFailure>(&reserved);
                if (!failure || *failure != ReserveFailure::kUnavailable) {
                    break;
                }
                // 选择和进入等待都持有本账本锁，容量通知也先取本锁，避免丢失释放唤醒。
                m_impl->condition.wait_until(lock, WallDeadline(deadline));
            }
        }
        if (parentFailure) {
            return parentFailure;
        }
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            return ExecutionOutcome::Rejected(
                *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                "子任务冻结发布不可用或会话硬接纳额度已满"
            );
        }
        call->root = root;
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        const auto selectedTarget = call->reservation->Target();
        call->inputSize = *inputSize;
        const auto& operation = selectedTarget.operation.operation;
        {
            std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
            if (!parentFailure) {
                parentFailure =
                    root->ValidateChildCall(caller, metadata.request.requestId, TaskTimePoint::clock::now());
            }
            if (!parentFailure && m_impl->closed) {
                parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kStopping, "子任务准备期间控制端关闭");
            }
            if (!parentFailure && TaskTimePoint::clock::now() >= deadline) {
                parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "子任务等待收尾信用时期限已到");
            }
            if (!parentFailure && !m_impl->nodes.IsCurrent({parentTarget.endpoint, parentTarget.nodeInstanceId})) {
                parentFailure =
                    ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子选择期间父节点代次已失效");
            }
            if (!parentFailure && m_impl->taskRecords >= m_impl->options.maxTaskRecords) {
                parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "任务记录或Compute信用容量已满");
            }
            if (parentFailure) {
                return parentFailure;
            }
            const auto childId = GenerateUuidV4();
            if (!m_impl->taskRoots.emplace(childId, root).second) {
                throw std::runtime_error("子任务身份重复");
            }
            std::variant<platform::ChildTaskAdmission, platform::TaskAdmissionFailure> admitted;
            try {
                platform::ChildTaskRequest childRequest;
                childRequest.callerTaskId = caller;
                childRequest.taskId = childId;
                childRequest.requestId = metadata.request.requestId;
                childRequest.release = selected.release;
                childRequest.operation = {operation.name, operation.kind};
                childRequest.deadline = deadline;
                admitted = root->tree.AdmitChild(std::move(childRequest), TaskTimePoint::clock::now());
                if (auto* failure = std::get_if<platform::TaskAdmissionFailure>(&admitted)) {
                    throw std::invalid_argument(AdmissionFailure(*failure).message);
                }
            } catch (...) {
                m_impl->taskRoots.erase(childId);
                throw;
            }
            const auto& child = std::get<platform::ChildTaskAdmission>(admitted);
            ++m_impl->taskRecords;
            try {
                m_impl->BindCall(call, operation, &child);
            } catch (...) {
                root->tree.DiscardUnboundTask(childId);
                m_impl->taskRoots.erase(childId);
                --m_impl->taskRecords;
                throw;
            }
        }
        return std::nullopt;
    } catch (const std::exception& error) {
        return ExecutionOutcome::Rejected(
            ExecutionCode::kInvalidArgument, "子调用授权或绑定失败：" + std::string(error.what())
        );
    }
}
std::variant<std::shared_ptr<TaskCoordinator::Task>, TaskReport> TaskCoordinator::PrepareChildTask(
    dcp::TaskStreamChildRequest metadata
)
{
    auto task = std::shared_ptr<Task>(new Task(std::make_shared<Call>(m_impl)));
    if (auto failure = PrepareChildTaskRecord(task, std::move(metadata))) {
        failure->ConfirmNotStarted();
        return TaskReport{
            std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)
        };
    }
    return task;
}
void TaskCoordinator::Close()
{
    std::vector<std::string> roots;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        m_impl->closed = true;
        m_impl->condition.notify_all();
        for (const auto& [id, root] : m_impl->roots) {
            (void)root;
            roots.push_back(id);
        }
    }
    for (const auto& id : roots) {
        CancelRoot(id, ExecutionCode::kStopping);
    }
}

}  // namespace dcp
