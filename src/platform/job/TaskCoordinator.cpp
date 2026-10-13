
#include "TaskCoordinator.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "TaskTree.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/NodeService.h"

namespace dcp {
namespace {

using execution_contract::BoundExecution;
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

template <typename TResult>
void Deliver(const std::function<void(TResult)>& done, TResult result) noexcept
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
    struct Call;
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
            Binding(
                NodeDispatchTarget selected, std::string request, PayloadEncoding encoding, std::size_t bytes,
                std::size_t resultSize, TaskTimePoint expiry
            )
                : target(std::move(selected))
                , requestId(std::move(request))
                , inputEncoding(encoding)
                , inputSize(bytes)
                , maxResultSize(resultSize)
                , deadline(expiry)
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
            bool HasReturningComputeCredit() const
            {
                return m_computeCredit &&
                       (m_executionExited || m_observedPhase == execution_contract::ExecutionPhase::kReturned ||
                        m_observedPhase == execution_contract::ExecutionPhase::kDrained);
            }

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

            NodeDispatchTarget target;
            std::string requestId;
            PayloadEncoding inputEncoding;
            std::size_t inputSize;
            std::size_t maxResultSize;
            TaskTimePoint deadline;
            std::string taskId;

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
        std::string rootTaskId;
        platform::TaskTree tree;
        TaskTimePoint deadline;
        std::unordered_map<std::string, Binding> destinations;
        std::size_t activeCalls = 0;
        bool finished = false;

        Root(
            const std::string& id, const execution_contract::ExecutionCall& invocation,
            const PluginOperation& operation, TaskTimePoint expiry
        )
            : rootTaskId(id)
            , tree(id, invocation.target, {operation.name, operation.kind}, invocation.frozenReleases, expiry)
            , deadline(expiry)
        {
        }

        std::optional<ExecutionOutcome> ValidateParent(const std::string& caller, TaskTimePoint now) const
        {
            if (auto failure = tree.ValidateCaller(caller, now)) {
                return AdmissionFailure(*failure);
            }
            const auto bound = destinations.find(caller);
            if (bound == destinations.end()) {
                return ExecutionOutcome::Failed(ExecutionCode::kInternal, "父任务缺少已绑定目的地");
            }
            if (now >= bound->second.deadline) {
                return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "父任务的较短期限已到");
            }
            return std::nullopt;
        }
    };

    struct Call
    {
        std::shared_ptr<Impl> owner;
        std::shared_ptr<Root> root;
        std::string taskId;
        NodeDispatchTarget target;
        std::shared_ptr<NodeReservation> reservation;
        std::mutex mutex;
        Completion done;
        TaskPayloadReceiverFactory receiveResult;
        execution_contract::ExecutionAuthorization boundMetadata;
        TaskTimePoint deadline;
        // 完成函数可以移出自己的捕获；副本在接管前建立，独立覆盖真实传输尾部。
        Completion completionLifetime;
        bool ownsCall = false;
        bool notified = false;
        bool forwarded = false;

        template <typename TCallback>
        static Completion CopyCompletion(const TCallback& callback)
        {
            // 回调复制可抛异常；先在独立函数对象中完成复制，再以 noexcept 移动建立 variant。
            auto copied = callback;
            return Completion(std::move(copied));
        }
        static Completion CopyCompletion(const Completion& completion)
        {
            return std::visit([](const auto& callback) { return CopyCompletion(callback); }, completion);
        }
        // 捕获副本准备失败时调用者仍拥有完成权；之后的移动接管不分配。
        template <typename TCompletion>
        Call(std::shared_ptr<Impl> service, TCompletion& completion)
            : owner(std::move(service))
            , done(CopyCompletion(completion))
            , completionLifetime(std::move(completion))
        {
        }
        ~Call()
        {
            std::visit([](auto& callback) { callback = {}; }, done);
            std::visit([](auto& callback) { callback = {}; }, completionLifetime);
            reservation.reset();
            std::shared_ptr<NodeReservation> releasing;
            if (ownsCall) {
                {
                    std::lock_guard<bthread::Mutex> lock(owner->mutex);
                    --root->activeCalls;
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        if (!forwarded) {
                            root->tree.CloseTask(taskId);
                            binding->second.RecordExecutionExit();
                        }
                        binding->second.RecordTransportDrain();
                        releasing = owner->ReleaseCompute(binding->second);
                    }
                    owner->ReclaimRoot(*root);
                }
                releasing.reset();
            }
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
            if (std::holds_alternative<TaskDone>(done)) {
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
            std::function<void(TResult)> completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!forwarded && !result.IsSucceeded() && !result.ExecutionMayContinue()) {
                    result.ConfirmNotStarted();
                }
                auto* callback = std::get_if<std::function<void(TResult)>>(&done);
                if (!notified && callback && *callback) {
                    completion = std::move(*callback);
                    notified = true;
                }
            }
            if (ownsCall) {
                std::lock_guard<bthread::Mutex> lock(owner->mutex);
                root->tree.CloseTask(taskId);
                if (result.IsSucceeded()) {
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        binding->second.Observe({taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}});
                    }
                }
                owner->condition.notify_all();
                if (result.WasNotStarted()) {
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        binding->second.RecordExecutionExit();
                    }
                }
            }
            if (!completion) {
                return;
            }
            // 完成捕获仍由 Call 保留到真实传输尾部；迟到的未启动证明只更新退出事实。
            if (ownsCall && (result.Code() == ExecutionCode::kTransportFailure ||
                             result.Code() == ExecutionCode::kInstanceMismatch)) {
                try {
                    owner->nodes.InvalidateSession(target);
                } catch (...) {
                    ERRLOG("节点失效通知异常，继续交付任务结果");
                }
            }
            Deliver(completion, std::move(result));
        }
    };

    Impl(
        std::string id, NodeService& service, TaskExecutionPort port, std::vector<TaskDependencyPolicy> policies,
        TaskCoordinatorOptions limits
    )
        : controlInstanceId(std::move(id))
        , nodes(service)
        , execution(std::move(port))
        , dependencies(std::move(policies))
        , options(limits)
    {
        if (!IsValidUuid(controlInstanceId) || !execution || options.maxRootTrees == 0 || options.maxTaskRecords == 0 ||
            options.maxComputeInvocations == 0) {
            throw std::invalid_argument("任务控制实例、派发端口或容量无效");
        }
        // 最近退出确认窗口上限复用任务记录容量，独立于活动树信用；不是无限历史。
        // 退役可以发生在 Call 析构；槽位在启动边界分配，之后只移动已有身份字符串。
        retiredExitOrder.resize(options.maxTaskRecords);
    }

    void ExecuteBound(const std::shared_ptr<Call>& call, BoundExecution invocation, TaskTimePoint deadline)
    {
        if (invocation.binding.taskId.empty()) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "任务派发缺少已绑定身份"));
            return;
        }
        // 目的地拥有副本和闭包在交付前建立；交付后异常只能保留未知执行，不能伪造未启动证明。
        auto target = call->target;
        if (!call->MarkForwarded()) {
            return;
        }
        execution(std::move(target), std::move(invocation), deadline, call->receiveResult, [call](TaskOutcome result) {
            call->Complete(std::move(result));
        });
    }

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
        const auto owned = roots.find(root.rootTaskId);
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
            const auto binding = root.destinations.find(task->taskId);
            if (binding == root.destinations.end()) {
                taskRoots.erase(task->taskId);
                continue;
            }
            const auto indexed = taskRoots.find(task->taskId);
            if (indexed == taskRoots.end()) {
                continue;
            }
            auto& oldest = retiredExitOrder[nextRetiredExit];
            if (!oldest.empty()) {
                // 淘汰后按未知 scope 拒绝；旧确认不能授权或修改之后的活动任务。
                taskRoots.erase(oldest);
            }
            // 同一索引节点从活动借用变成已确认退出；不在 noexcept 析构路径新建 map 节点。
            indexed->second.emplace<RetiredExit>(RetiredExit{
                std::move(binding->second.target.nodeInstanceId), std::move(binding->second.target.pluginInstanceId)
            });
            oldest = std::move(binding->second.taskId);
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
        const std::shared_ptr<Call>& call, const execution_contract::CallMetadata& metadata,
        const PluginOperation& operation, TaskTimePoint deadline, const platform::ChildTaskAdmission* child = nullptr
    )
    {
        auto& root = *call->root;
        const auto& target = call->target;
        const std::string taskId = child ? child->taskId : root.rootTaskId;
        const auto task = root.tree.Find(taskId);
        const dcp::PluginRelease selectedRelease{
            target.descriptor.release.pluginId, target.descriptor.release.version,
            target.descriptor.release.packageDigest
        };
        if (task == root.tree.End() || task->release != selectedRelease ||
            task->operation != platform::TaskOperation{operation.name, operation.kind}) {
            throw std::runtime_error("选择的发布和操作与已准入任务不符");
        }
        call->taskId = taskId;
        Root::Binding binding{
            target, metadata.requestId, operation.inputEncoding, metadata.inputSize, metadata.maxResultSize, deadline
        };
        binding.taskId = call->taskId;
        binding.RetainCall(call, call->reservation, operation.kind == PluginOperationKind::kCompute);
        const auto [installed, inserted] = root.destinations.emplace(call->taskId, std::move(binding));
        if (!inserted) {
            throw std::runtime_error("任务已经持有执行资源");
        }
        try {
            if (!root.tree.BindExecution(taskId, {controlInstanceId, target.nodeInstanceId, target.pluginInstanceId})) {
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

    std::string controlInstanceId;
    NodeService& nodes;
    TaskExecutionPort execution;
    std::vector<TaskDependencyPolicy> dependencies;
    TaskCoordinatorOptions options;
    bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    std::unordered_map<std::string, std::shared_ptr<Root>> roots;
    std::unordered_map<std::string, std::variant<std::weak_ptr<Root>, RetiredExit>> taskRoots;
    std::vector<std::string> retiredExitOrder;
    std::size_t nextRetiredExit = 0;
    std::size_t taskRecords = 0;
    std::size_t computeInvocations = 0;
    ExecutionCancelPort cancel;
    bool closed = false;
};

TaskCoordinator::TaskCoordinator(
    std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution,
    std::vector<TaskDependencyPolicy> dependencies, TaskCoordinatorOptions options
)
    : m_impl(std::make_shared<Impl>(
          std::move(controlInstanceId), nodes, std::move(execution), std::move(dependencies), options
      ))
{
}

TaskCoordinator::~TaskCoordinator() = default;

NodeAdmission TaskCoordinator::InspectRoot(execution_contract::ExecutionCall& invocation) const
{
    if (!invocation.frozenReleases) {
        invocation.frozenReleases = m_impl->nodes.FreezeReleases();
    }
    const auto release = invocation.frozenReleases->find(invocation.target.pluginId);
    if (release == invocation.frozenReleases->end() ||
        (!invocation.target.version.empty() && invocation.target != release->second)) {
        return NodeAdmissionFailure::kContractNotFound;
    }
    invocation.target = release->second;
    return m_impl->nodes.CheckAdmission(
        execution_contract::MakePluginSelection(invocation), invocation.request.inputData.size(),
        invocation.maxResultSize
    );
}

std::optional<ExecutionOutcome> TaskCoordinator::AdmitRoot(
    const std::string& jobId, execution_contract::ExecutionCall& invocation, TaskTimePoint deadline,
    std::optional<PayloadEncoding> expectedOutputEncoding
)
{
    if (!invocation.frozenReleases && std::holds_alternative<NodeAdmissionFailure>(InspectRoot(invocation))) {
        return ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "没有可冻结的最高在线发布");
    }
    const auto selection = execution_contract::MakePluginSelection(invocation);
    // Job 预留与任务树冻结之间目录可能变化，仍通过精确索引复核，不复制全目录。
    const auto admission =
        m_impl->nodes.CheckAdmission(selection, invocation.request.inputData.size(), invocation.maxResultSize);
    const auto* operation = std::get_if<PluginOperation>(&admission);
    if (!operation || (expectedOutputEncoding && operation->outputEncoding != *expectedOutputEncoding)) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务容量或已预留的输出合同发生变化");
    }
    if (invocation.request.inputEncoding != operation->inputEncoding) {
        return ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "根输入编码与冻结操作不一致");
    }
    if (operation->visibility != PluginOperationVisibility::kPublic) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务只允许公开操作且不能携带作用域");
    }
    auto root = std::make_shared<Impl::Root>(jobId, invocation, *operation, deadline);
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->closed || m_impl->roots.size() >= m_impl->options.maxRootTrees ||
        m_impl->taskRecords >= m_impl->options.maxTaskRecords || m_impl->taskRoots.count(jobId) != 0 ||
        !m_impl->roots.emplace(jobId, std::move(root)).second) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务树准入已关闭或容量已满");
    }
    ++m_impl->taskRecords;
    try {
        m_impl->taskRoots.emplace(jobId, m_impl->roots.at(jobId));
    } catch (...) {
        m_impl->roots.erase(jobId);
        --m_impl->taskRecords;
        throw;
    }
    return std::nullopt;
}

void TaskCoordinator::FinishRoot(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(jobId);
    if (found != m_impl->roots.end()) {
        found->second->tree.Close();
        const auto root = found->second;
        root->finished = true;
        m_impl->ReclaimRoot(*root);
    }
}

bool TaskCoordinator::ReportExecutionExited(const std::string& taskId)
{
    std::shared_ptr<NodeReservation> releasing;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto root = m_impl->ActiveRoot(taskId);
        if (!root) {
            return false;
        }
        const auto binding = root->destinations.find(taskId);
        if (binding == root->destinations.end()) {
            return false;
        }
        binding->second.RecordExecutionExit();
        releasing = m_impl->ReleaseCompute(binding->second);
        m_impl->ReclaimRoot(*root);
    }
    releasing.reset();
    return true;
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
    while (!m_impl->roots.empty()) {
        if (TaskTimePoint::clock::now() >= deadline) {
            return false;
        }
        m_impl->condition.wait_until(lock, WallDeadline(deadline));
    }
    return true;
}

std::optional<execution_contract::ExecutionProgress> TaskCoordinator::RootProgress(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(jobId);
    if (found == m_impl->roots.end()) {
        return std::nullopt;
    }
    const auto binding = found->second->destinations.find(jobId);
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
    if (state.progress && !execution_contract::IsValidExecutionProgress(*state.progress)) {
        return false;
    }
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
                } else if (binding->second.taskId != state.taskId ||
                           (!reporterInstanceId.empty() && binding->second.target.nodeInstanceId != reporterInstanceId
                           )) {
                    rejectedReport = "任务目标身份不匹配：expected_node=" + binding->second.target.nodeInstanceId;
                } else {
                    target = binding->second.target;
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
            "拒绝执行退出报告：task_id=%s phase=%d reporter=%s reason=%s", state.taskId.c_str(),
            static_cast<int>(state.phase), reporterInstanceId.c_str(), rejectedReport.c_str()
        );
        return false;
    }
    releasing.reset();
    if (state.phase == execution_contract::ExecutionPhase::kDrained) {
        return true;
    }
    // 取消可能早于节点登记到达；后续准确状态报告再次传播，不重放执行。
    if (reason && m_impl->cancel) {
        m_impl->cancel(target, state.taskId, *reason);
    }
    return true;
}

bool TaskCoordinator::CancelRoot(const std::string& jobId, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    std::vector<std::shared_ptr<Impl::Call>> calls;
    std::vector<std::pair<NodeDispatchTarget, std::string>> targets;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->roots.find(jobId);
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
                targets.emplace_back(binding.target, binding.taskId);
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
        if (m_impl->cancel) {
            m_impl->cancel(target, taskId, reason);
        }
    }
    return true;
}

bool TaskCoordinator::CancelChild(
    const std::string& caller, const std::string& requestId, const std::string& requesterInstanceId,
    const std::string& callerPluginInstanceId
)
{
    if (requestId.empty() || requestId.size() > 128) {
        return false;
    }
    std::vector<std::pair<NodeDispatchTarget, std::string>> targets;
    std::vector<std::shared_ptr<Impl::Call>> calls;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto activeRoot = m_impl->ActiveRoot(caller);
        if (!activeRoot || activeRoot->ValidateParent(caller, TaskTimePoint::clock::now())) {
            return false;
        }
        auto& root = *activeRoot;
        const auto& parent = root.destinations.at(caller);
        if (!requesterInstanceId.empty() && (parent.target.nodeInstanceId != requesterInstanceId ||
                                             parent.target.pluginInstanceId != callerPluginInstanceId)) {
            return false;
        }
        const auto cancelled = root.tree.CancelChildCalls(caller, requestId, TaskTimePoint::clock::now());
        const auto* pending = std::get_if<std::vector<std::string>>(&cancelled);
        if (!pending) {
            return false;
        }
        for (const auto& id : *pending) {
            const auto foundBinding = root.destinations.find(id);
            if (foundBinding == root.destinations.end()) {
                continue;
            }
            auto& binding = foundBinding->second;
            if (!binding.ExecutionExited()) {
                binding.RequestCancel(ExecutionCode::kCancelled);
                targets.emplace_back(binding.target, binding.taskId);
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
        if (m_impl->cancel) {
            m_impl->cancel(target, taskId, ExecutionCode::kCancelled);
        }
    }
    return true;
}

std::optional<ExecutionOutcome> TaskCoordinator::ConfirmTaskBinding(execution_contract::ExecutionAuthorization& metadata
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
            taskId, metadata.selection.release, {metadata.selection.operation, root.tree.Find(taskId)->operation.kind},
            TaskTimePoint::clock::now()
        )) {
        return AdmissionFailure(*failure);
    }
    const auto bound = root.destinations.find(taskId);
    if (bound == root.destinations.end()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行目的地没有绑定");
    }
    const auto& binding = bound->second;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(binding.deadline - TaskTimePoint::clock::now());
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "该任务的绑定期限已到");
    }
    const auto selection = metadata.selection;
    if (binding.requestId != metadata.requestId || binding.inputEncoding != metadata.inputEncoding ||
        metadata.inputSize != binding.inputSize || metadata.maxResultSize > binding.maxResultSize ||
        metadata.binding.rootTaskId != root.rootTaskId ||
        metadata.binding.nodeInstanceId != binding.target.nodeInstanceId ||
        (!metadata.requesterInstanceId.empty() && metadata.requesterInstanceId != binding.target.nodeInstanceId) ||
        metadata.binding.pluginInstanceId != binding.target.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding.target.endpoint, binding.target.nodeInstanceId})) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kInstanceMismatch, "执行关联、输入长度、预算或节点代次与控制绑定不符"
        );
    }
    metadata.remainingTimeout = std::min(metadata.remainingTimeout, static_cast<std::uint64_t>(remaining.count()));
    return std::nullopt;
}

void TaskCoordinator::ExecuteRoot(
    const std::string& jobId, execution_contract::ExecutionCall invocation, TaskTimePoint deadline,
    TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    std::shared_ptr<Impl::Call> call;
    std::optional<ExecutionOutcome> capacityFailure;
    try {
        if (jobId.empty()) {
            DeliverRoot(
                std::move(done), ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务缺少控制准入")
            );
            return;
        }
        call = std::make_shared<Impl::Call>(m_impl, done);
        call->receiveResult = std::move(receiveResult);
        auto reserved = m_impl->nodes.ReserveNode(
            execution_contract::MakePluginSelection(invocation), invocation.request.inputData.size(),
            invocation.maxResultSize
        );
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            call->Fail(ExecutionOutcome::Rejected(
                *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                "根任务的精确发布不可用或逻辑会话已满"
            ));
            return;
        }
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        call->target = call->reservation->Target();
        const auto& id = jobId;
        const auto* operation = FindPluginOperation(call->target.descriptor.operations, invocation.request.operation);
        if (!operation || !call->target.descriptor.Matches(execution_contract::MakePluginSelection(invocation)) ||
            invocation.request.inputEncoding != operation->inputEncoding) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "根任务派发合同不符"));
            return;
        }
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            const auto root = m_impl->roots.find(id);
            if (root == m_impl->roots.end() || m_impl->closed || deadline <= TaskTimePoint::clock::now()) {
                throw std::runtime_error("根任务已关闭或期限已到");
            }
            call->root = root->second;
            if (operation->kind == PluginOperationKind::kCompute &&
                m_impl->computeInvocations >= m_impl->options.maxComputeInvocations) {
                capacityFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "控制端Compute信用已满");
            } else {
                deadline = std::min(deadline, call->root->deadline);
                m_impl->BindCall(
                    call,
                    {execution_contract::MakePluginSelection(invocation), invocation.request.requestId,
                     invocation.request.inputData.size(), invocation.remainingTimeout, invocation.maxResultSize,
                     invocation.request.inputEncoding},
                    *operation, deadline
                );
            }
        }
        if (capacityFailure) {
            call->Fail(std::move(*capacityFailure));
            return;
        }
        BoundExecution execution{
            std::move(invocation.target),
            std::move(invocation.request),
            invocation.remainingTimeout,
            invocation.maxResultSize,
            {call->taskId, call->root->rootTaskId, m_impl->controlInstanceId, call->target.nodeInstanceId,
             call->target.pluginInstanceId},
            {}
        };
        m_impl->ExecuteBound(call, std::move(execution), deadline);
    } catch (const std::exception& error) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInternal, "根任务绑定或派发异常：" + std::string(error.what()), {}, std::nullopt,
            call && call->WasForwarded()
        );
        if (call) {
            call->Fail(std::move(failure));
        } else {
            DeliverRoot(std::move(done), std::move(failure));
        }
    }
}

struct TaskCoordinator::Task::Impl
{
    std::shared_ptr<TaskCoordinator::Impl::Call> call;
};
TaskCoordinator::Task::Task(std::unique_ptr<Task::Impl> impl)
    : m_impl(std::move(impl))
{
}
TaskCoordinator::Task::~Task() = default;
const NodeDispatchTarget& TaskCoordinator::Task::Target() const noexcept
{
    return m_impl->call->target;
}
const execution_contract::ExecutionAuthorization& TaskCoordinator::Task::Metadata() const noexcept
{
    return m_impl->call->boundMetadata;
}
TaskTimePoint TaskCoordinator::Task::Deadline() const noexcept
{
    return m_impl->call->deadline;
}
bool TaskCoordinator::Task::Begin()
{
    return m_impl->call->MarkForwarded();
}
void TaskCoordinator::Task::Complete(TaskReport report)
{
    m_impl->call->Complete(std::move(report));
}
void TaskCoordinator::Task::ObserveReturned()
{
    const auto& call = m_impl->call;
    std::lock_guard<bthread::Mutex> lock(call->owner->mutex);
    if (!call->ownsCall) {
        return;
    }
    const auto binding = call->root->destinations.find(call->taskId);
    if (binding != call->root->destinations.end()) {
        binding->second.Observe({call->taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}});
        call->owner->condition.notify_all();
    }
}
void TaskCoordinator::PrepareChildTaskRecord(
    const std::shared_ptr<Task>& task, execution_contract::ChildCallMetadata metadata, TaskTimePoint deadline
)
{
    const auto& call = task->m_impl->call;
    try {
        if (!metadata.expectedControlInstanceId.empty() &&
            metadata.expectedControlInstanceId != m_impl->controlInstanceId) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "父任务所属控制代次已失效"));
            return;
        }
        const auto& callerTaskId = metadata.callerTaskId;
        if (callerTaskId.empty()) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用必须只携带父作用域"));
            return;
        }
        const auto caller = callerTaskId;
        std::shared_ptr<Impl::Root> root;
        NodeDispatchTarget parentTarget;
        std::optional<ExecutionOutcome> parentFailure;
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            root = m_impl->ActiveRoot(caller);
            if (m_impl->closed || !root) {
                throw std::invalid_argument("根任务树已关闭");
            }
            parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
            if (!parentFailure) {
                if (const auto failure =
                        root->tree.ValidateChildCall(caller, metadata.call.requestId, TaskTimePoint::clock::now())) {
                    parentFailure = AdmissionFailure(*failure);
                }
            }
            if (!parentFailure) {
                if (m_impl->taskRecords >= m_impl->options.maxTaskRecords) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "全局任务记录容量已满");
                }
            }
            if (!parentFailure) {
                const auto& parent = root->destinations.at(caller);
                parentTarget = parent.target;
                const auto* frozen = root->tree.FrozenRelease(metadata.call.selection.release.pluginId);
                if (!frozen ||
                    (!metadata.call.selection.release.version.empty() && metadata.call.selection.release != *frozen)) {
                    parentFailure = ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "目标不在根接纳的冻结发布中");
                } else {
                    metadata.call.selection.release = *frozen;
                }
                if (!metadata.requesterInstanceId.empty() &&
                    (metadata.requesterInstanceId != parentTarget.nodeInstanceId ||
                     metadata.callerPluginInstanceId != parentTarget.pluginInstanceId)) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父调用实例与绑定不符");
                }
                deadline = std::min(deadline, parent.deadline);
            }
        }
        if (parentFailure) {
            call->Fail(std::move(*parentFailure));
            return;
        }
        if (!m_impl->nodes.IsCurrent({parentTarget.endpoint, parentTarget.nodeInstanceId})) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "父执行节点代次已失效"));
            return;
        }
        auto reserved =
            m_impl->nodes.ReserveNode(metadata.call.selection, metadata.call.inputSize, metadata.call.maxResultSize);
        if (auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            call->Fail(ExecutionOutcome::Rejected(
                *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                "子任务的精确发布不可用或逻辑会话已满"
            ));
            return;
        }
        call->root = root;
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        const auto& selectedReservation = *call->reservation;
        call->target = selectedReservation.Target();
        const auto& operation =
            *FindPluginOperation(call->target.descriptor.operations, metadata.call.selection.operation);
        if (operation.visibility == PluginOperationVisibility::kInternal &&
            parentTarget.descriptor.release.pluginId != metadata.call.selection.release.pluginId) {
            const auto allowed =
                std::any_of(m_impl->dependencies.begin(), m_impl->dependencies.end(), [&](const auto& policy) {
                    return policy.root == parentTarget.descriptor.release.pluginId &&
                           std::any_of(policy.dependencies.begin(), policy.dependencies.end(), [&](const auto& id) {
                               return id == metadata.call.selection.release.pluginId;
                           });
                });
            if (!allowed) {
                call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "跨插件 Internal 依赖未声明"));
                return;
            }
        }
        if (metadata.call.inputEncoding != PayloadEncoding::kUnspecified &&
            metadata.call.inputEncoding != operation.inputEncoding) {
            call->Fail(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用输入编码与冻结操作不一致"));
            return;
        }
        {
            std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
            const bool nativeDelivery = std::holds_alternative<TaskReportDone>(call->done);
            while (nativeDelivery && !m_impl->closed && operation.kind == PluginOperationKind::kCompute &&
                   m_impl->computeInvocations >= m_impl->options.maxComputeInvocations &&
                   std::any_of(root->destinations.begin(), root->destinations.end(), [](const auto& entry) {
                       return entry.second.HasReturningComputeCredit();
                   })) {
                parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
                if (parentFailure || TaskTimePoint::clock::now() >= deadline) {
                    break;
                }
                // 成功回传早于执行/通信尾部；等待已返回任务交还信用，不增加执行队列或重试执行。
                // 有界唤醒同时复核父取消及目录代次，等待仍受原绝对期限约束。
                const auto recheck = std::min(deadline, TaskTimePoint::clock::now() + std::chrono::milliseconds(20));
                m_impl->condition.wait_until(lock, WallDeadline(recheck));
            }
            if (!parentFailure) {
                parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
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
            if (!parentFailure && (m_impl->taskRecords >= m_impl->options.maxTaskRecords ||
                                   (operation.kind == PluginOperationKind::kCompute &&
                                    m_impl->computeInvocations >= m_impl->options.maxComputeInvocations))) {
                parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "任务记录或Compute信用容量已满");
            }
            if (!parentFailure) {
                if (const auto failure =
                        root->tree.ValidateChildCall(caller, metadata.call.requestId, TaskTimePoint::clock::now())) {
                    parentFailure = AdmissionFailure(*failure);
                }
            }
            if (!parentFailure) {
                const auto childId = GenerateUuidV4();
                if (!m_impl->taskRoots.emplace(childId, root).second) {
                    throw std::runtime_error("子任务身份重复");
                }
                std::variant<platform::ChildTaskAdmission, platform::TaskAdmissionFailure> admitted;
                try {
                    admitted = root->tree.AdmitChild(
                        caller, childId, metadata.call.requestId, metadata.call.selection.release,
                        {operation.name, operation.kind}, deadline, TaskTimePoint::clock::now()
                    );
                    if (auto* failure = std::get_if<platform::TaskAdmissionFailure>(&admitted)) {
                        throw std::invalid_argument(AdmissionFailure(*failure).message);
                    }
                } catch (...) {
                    m_impl->taskRoots.erase(childId);
                    throw;
                }
                const auto& child = std::get<platform::ChildTaskAdmission>(admitted);
                ++m_impl->taskRecords;
                deadline = std::min(deadline, root->deadline);
                try {
                    m_impl->BindCall(call, metadata.call, operation, deadline, &child);
                } catch (...) {
                    root->tree.DiscardUnboundTask(childId);
                    m_impl->taskRoots.erase(childId);
                    --m_impl->taskRecords;
                    throw;
                }
            }
        }
        if (parentFailure) {
            call->Fail(std::move(*parentFailure));
            return;
        }
        call->deadline = deadline;
        call->boundMetadata = {
            metadata.call.selection,
            {call->taskId, call->root->rootTaskId, m_impl->controlInstanceId, call->target.nodeInstanceId,
             call->target.pluginInstanceId},
            metadata.call.requestId,
            metadata.call.remainingTimeout,
            metadata.call.maxResultSize,
            metadata.call.inputSize,
            {},
            operation.inputEncoding
        };
    } catch (const std::exception& error) {
        call->Fail(ExecutionOutcome::Rejected(
            ExecutionCode::kInvalidArgument, "子调用授权或绑定失败：" + std::string(error.what())
        ));
    }
}
std::variant<std::shared_ptr<TaskCoordinator::Task>, TaskReport> TaskCoordinator::PrepareChildTask(
    execution_contract::ChildCallMetadata metadata, TaskTimePoint deadline
)
{
    auto rejected = std::make_shared<std::optional<TaskReport>>();
    TaskReportDone completion = [rejected](TaskReport report) { rejected->emplace(std::move(report)); };
    auto impl = std::make_unique<Task::Impl>();
    impl->call = std::make_shared<Impl::Call>(m_impl, completion);
    auto task = std::shared_ptr<Task>(new Task(std::move(impl)));
    PrepareChildTaskRecord(task, std::move(metadata), deadline);
    auto& failure = *rejected;
    if (failure) {
        return std::move(*failure);
    }
    task->m_impl->call->done = TaskReportDone{[](TaskReport) {}};
    task->m_impl->call->completionLifetime = TaskReportDone{[](TaskReport) {}};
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
