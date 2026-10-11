
#include "TaskCoordinator.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "TaskTree.h"
#include "data/ProducerDataStore.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/NodeService.h"

namespace dcp {
namespace {

using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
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

void Deliver(const ExecutionDone& done, ExecutionOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (...) {
        ERRLOG("子调用完成通知异常，完成权已交付");
    }
}
void DeliverRoot(ExecutionDone done, ExecutionOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (...) {
        ERRLOG("根任务完成通知异常，完成权已交付");
    }
}
}  // namespace

struct TaskCoordinator::Impl : std::enable_shared_from_this<Impl>
{
    struct Call;
    struct Root
    {
        struct Binding
        {
            Binding(
                NodeDispatchTarget selected, std::string request, PayloadSchema schema, std::size_t bytes,
                std::size_t resultBytes, TaskTimePoint expiry
            )
                : target(std::move(selected))
                , requestId(std::move(request))
                , inputSchema(std::move(schema))
                , inputBytes(bytes)
                , maxResultBytes(resultBytes)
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
            PayloadSchema inputSchema;
            std::size_t inputBytes;
            std::size_t maxResultBytes;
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
            const PluginOperation& operation, std::vector<dcp::PluginRelease> dependencies, TaskTimePoint expiry
        )
            : rootTaskId(id)
            , tree(id, invocation.target, {operation.name, operation.kind}, std::move(dependencies), expiry)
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
        ExecutionDone done;
        // 完成函数可以移出自己的捕获；副本在接管前建立，独立覆盖真实传输尾部。
        ExecutionDone completionLifetime;
        bool ownsCall = false;
        bool notified = false;
        bool forwarded = false;

        // 捕获副本准备失败时调用者仍拥有完成权；之后的移动接管不分配。
        Call(std::shared_ptr<Impl> service, ExecutionDone& completion)
            : owner(std::move(service))
            , done(completion)
            , completionLifetime(std::move(completion))
        {
        }
        ~Call()
        {
            done = {};
            completionLifetime = {};
            reservation.reset();
            std::shared_ptr<NodeReservation> releasing;
            if (ownsCall) {
                {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    --root->activeCalls;
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        if (!forwarded) {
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
        void MarkForwarded()
        {
            std::lock_guard<std::mutex> lock(mutex);
            forwarded = true;
        }
        bool WasForwarded()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return forwarded;
        }

        void Complete(ExecutionOutcome result)
        {
            const ExecutionDone* completion = nullptr;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!forwarded && !result.IsSucceeded() && !result.ExecutionMayContinue()) {
                    result.ConfirmNotStarted();
                }
                if (!notified && done) {
                    completion = &done;
                    notified = true;
                }
            }
            if (ownsCall) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                root->tree.CloseTask(taskId);
                if (result.WasNotStarted()) {
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        binding->second.RecordExecutionExit();
                    }
                }
            }
            if (result.WasNotStarted() && owner->dataStore && !taskId.empty()) {
                try {
                    owner->dataStore->CancelTask(taskId);
                } catch (...) {
                    ERRLOG("未派发输入撤销异常，仍交付结果并由数据期限回收");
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
            Deliver(*completion, std::move(result));
        }
    };

    Impl(
        std::string id, NodeService& service, TaskExecutionPort port, std::vector<TaskDependencyPolicy> policies,
        TaskCoordinatorOptions limits, data::ProducerDataStore* inputStore
    )
        : controlInstanceId(std::move(id))
        , nodes(service)
        , execution(std::move(port))
        , dataStore(inputStore)
        , dependencies(std::move(policies))
        , options(limits)
    {
        if (!IsValidUuid(controlInstanceId) || !execution.execute || options.maxRootTrees == 0 ||
            options.maxTaskRecords == 0 || options.maxComputeInvocations == 0) {
            throw std::invalid_argument("任务控制实例、派发端口或容量无效");
        }
    }

    void ExecuteBound(const std::shared_ptr<Call>& call, BoundExecution invocation, TaskTimePoint deadline)
    {
        if (invocation.binding.taskId.empty()) {
            call->Complete(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "任务派发缺少已绑定身份"));
            return;
        }
        ExecutionDone completion = [call](ExecutionOutcome outcome) { call->Complete(std::move(outcome)); };
        if (dataStore && invocation.request.input.IsInline() &&
            invocation.request.input.ByteSize() > data::kInlineBytes) {
            auto lifetime = std::make_shared<ExecutionDone>(completion);
            if (auto failure = dataStore->Externalize(
                    invocation.request.input, controlInstanceId, deadline, std::move(lifetime),
                    data::DataOrigin{invocation.binding.rootTaskId, invocation.binding.taskId},
                    data::DataPublishMode::kDelegateConsumption
                )) {
                call->Complete(
                    ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "任务输入数据发布失败：" + failure->message)
                );
                return;
            }
        }
        // 目的地拥有副本和闭包在交付前建立；交付后异常只能保留未知执行，不能伪造未启动证明。
        auto target = call->target;
        call->MarkForwarded();
        execution.execute(std::move(target), std::move(invocation), deadline, std::move(completion));
    }

    void ReclaimRoot(const Root& root)
    {
        if (!root.finished || root.activeCalls != 0 ||
            std::any_of(root.destinations.begin(), root.destinations.end(), [](const auto& entry) {
                return !entry.second.ExecutionExited();
            })) {
            return;
        }
        taskRecords -= root.tree.CreatedTasks();
        for (auto task = root.tree.Begin(); task != root.tree.End(); ++task) {
            taskRoots.erase(task->taskId);
        }
        roots.erase(root.rootTaskId);
        condition.notify_all();
    }

    std::shared_ptr<NodeReservation> ReleaseCompute(Root::Binding& binding)
    {
        if (binding.ReleaseComputeCredit()) {
            --computeInvocations;
        }
        return binding.TakeReleasedReservation();
    }

    // 调用方持有账本锁并完成各自准入；子任务身份来自已接纳结果，缺失时绑定根任务。
    // taskId、预留和计数作为同一次接管安装，之后由 Call 的真实尾部与退出报告共同归还。
    template <typename TInvocation>
    void BindCall(
        const std::shared_ptr<Call>& call, const TInvocation& invocation, const PluginOperation& operation,
        TaskTimePoint deadline, const platform::ChildTaskAdmission* child = nullptr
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
        Root::Binding binding{target,
                              invocation.request.requestId,
                              operation.input,
                              invocation.request.input.ByteSize(),
                              invocation.maxResultBytes,
                              deadline};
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
    data::ProducerDataStore* dataStore;
    std::vector<TaskDependencyPolicy> dependencies;
    TaskCoordinatorOptions options;
    std::mutex mutex;
    std::condition_variable condition;
    std::unordered_map<std::string, std::shared_ptr<Root>> roots;
    std::unordered_map<std::string, std::weak_ptr<Root>> taskRoots;
    std::size_t taskRecords = 0;
    std::size_t computeInvocations = 0;
    ExecutionCancelPort cancel;
    bool closed = false;
};

TaskCoordinator::TaskCoordinator(
    std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution,
    std::vector<TaskDependencyPolicy> dependencies, TaskCoordinatorOptions options, data::ProducerDataStore* dataStore
)
    : m_impl(std::make_shared<Impl>(
          std::move(controlInstanceId), nodes, std::move(execution), std::move(dependencies), options, dataStore
      ))
{
}

TaskCoordinator::~TaskCoordinator() = default;

NodeAdmission TaskCoordinator::InspectRoot(const execution_contract::ExecutionCall& invocation) const
{
    return m_impl->nodes.CheckAdmission(
        execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
        invocation.maxResultBytes
    );
}

std::optional<ExecutionOutcome> TaskCoordinator::AdmitRoot(
    const std::string& jobId, execution_contract::ExecutionCall& invocation, TaskTimePoint deadline,
    std::optional<PayloadSchema> expectedOutput
)
{
    const auto selection = execution_contract::MakePluginSelection(invocation);
    // Job 预留与任务树冻结之间目录可能变化，仍通过精确索引复核，不复制全目录。
    const auto admission =
        m_impl->nodes.CheckAdmission(selection, invocation.request.input.ByteSize(), invocation.maxResultBytes);
    const auto* operation = std::get_if<PluginOperation>(&admission);
    if (!operation || (expectedOutput && operation->output != *expectedOutput)) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务容量或已预留的输出合同发生变化");
    }
    if (operation->visibility != PluginOperationVisibility::kPublic) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务只允许公开操作且不能携带作用域");
    }
    std::vector<dcp::PluginRelease> dependencies;
    for (const auto& policy : m_impl->dependencies) {
        if (policy.root == invocation.target) {
            dependencies = policy.dependencies;
            break;
        }
    }
    auto root = std::make_shared<Impl::Root>(jobId, invocation, *operation, std::move(dependencies), deadline);
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->taskRoots.find(taskId);
        if (found == m_impl->taskRoots.end()) {
            return false;
        }
        const auto root = found->second.lock();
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    return m_impl->condition.wait_until(lock, deadline, [this] { return m_impl->roots.empty(); });
}

std::optional<execution_contract::ExecutionProgress> TaskCoordinator::RootProgress(const std::string& jobId) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto root = m_impl->taskRoots.find(state.taskId);
        if (root == m_impl->taskRoots.end()) {
            return false;
        }
        const auto binding = root->second.lock()->destinations.find(state.taskId);
        if (binding == root->second.lock()->destinations.end() || binding->second.taskId != state.taskId ||
            (!reporterInstanceId.empty() && binding->second.target.nodeInstanceId != reporterInstanceId)) {
            return false;
        }
        target = binding->second.target;
        binding->second.Observe(state);
        reason = binding->second.StopReason();
    }
    if (state.phase == execution_contract::ExecutionPhase::kDrained) {
        return ReportExecutionExited(state.taskId);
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
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->roots.find(jobId);
        if (found == m_impl->roots.end()) {
            return false;
        }
        const auto root = found->second;
        root->tree.Close();
        root->finished = true;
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
    if (m_impl->dataStore) {
        m_impl->dataStore->CancelRoot(jobId);
    }
    for (const auto& call : calls) {
        const bool executionMayContinue = true;
        call->Complete(ExecutionOutcome::Failed(reason, "根任务树已终止", {}, std::nullopt, executionMayContinue));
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
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->taskRoots.find(caller);
        if (found == m_impl->taskRoots.end() ||
            found->second.lock()->ValidateParent(caller, TaskTimePoint::clock::now())) {
            return false;
        }
        auto& root = *found->second.lock();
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
        call->Complete(ExecutionOutcome::Failed(
            ExecutionCode::kCancelled, "子调用树已取消", {}, std::nullopt, executionMayContinue
        ));
    }
    for (const auto& [target, taskId] : targets) {
        if (m_impl->dataStore) {
            m_impl->dataStore->CancelTask(taskId);
        }
        if (m_impl->cancel) {
            m_impl->cancel(target, taskId, ExecutionCode::kCancelled);
        }
    }
    return true;
}

std::optional<ExecutionOutcome> TaskCoordinator::AuthorizeExecution(execution_contract::ExecutionAuthorization& metadata
) const
{
    if (metadata.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto& taskId = metadata.binding.taskId;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->taskRoots.find(taskId);
    if (m_impl->closed || found == m_impl->taskRoots.end() ||
        metadata.binding.controlInstanceId != m_impl->controlInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 taskId 未由当前控制任务树绑定");
    }
    auto& root = *found->second.lock();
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
    if (binding.requestId != metadata.requestId || binding.inputSchema != selection.input ||
        metadata.inputBytes != binding.inputBytes || metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.binding.rootTaskId != root.rootTaskId ||
        metadata.binding.nodeInstanceId != binding.target.nodeInstanceId ||
        (!metadata.requesterInstanceId.empty() && metadata.requesterInstanceId != binding.target.nodeInstanceId) ||
        metadata.binding.pluginInstanceId != binding.target.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding.target.endpoint, binding.target.nodeInstanceId})) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kInstanceMismatch, "执行关联、输入长度、预算或节点代次与控制绑定不符"
        );
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    return std::nullopt;
}

void TaskCoordinator::ExecuteRoot(
    const std::string& jobId, execution_contract::ExecutionCall invocation, TaskTimePoint deadline, ExecutionDone done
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
        auto reserved = m_impl->nodes.ReserveNode(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
            invocation.maxResultBytes
        );
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            call->Complete(ExecutionOutcome::Rejected(
                *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                "根任务的精确发布不可用或逻辑会话已满"
            ));
            return;
        }
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        call->target = call->reservation->Target();
        const auto& id = jobId;
        const auto* operation = FindPluginOperation(call->target.descriptor.operations, invocation.request.operation);
        if (!operation || !call->target.descriptor.Matches(execution_contract::MakePluginSelection(invocation))) {
            call->Complete(ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "根任务派发合同不符"));
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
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
                m_impl->BindCall(call, invocation, *operation, deadline);
            }
        }
        if (capacityFailure) {
            call->Complete(std::move(*capacityFailure));
            return;
        }
        BoundExecution execution{
            std::move(invocation.target),
            std::move(invocation.request),
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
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
            call->Complete(std::move(failure));
        } else {
            DeliverRoot(std::move(done), std::move(failure));
        }
    }
}

void TaskCoordinator::InvokeChild(
    execution_contract::ChildInvocation invocation, TaskTimePoint deadline, ExecutionDone done
)
{
    std::shared_ptr<Impl::Call> call;
    try {
        const auto& callerTaskId = invocation.callerTaskId;
        if (callerTaskId.empty()) {
            Deliver(
                std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用必须只携带父作用域")}
            );
            return;
        }
        const auto caller = callerTaskId;
        std::shared_ptr<Impl::Root> root;
        NodeDispatchTarget parentTarget;
        std::optional<ExecutionOutcome> parentFailure;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            const auto found = m_impl->taskRoots.find(caller);
            if (m_impl->closed || found == m_impl->taskRoots.end()) {
                throw std::invalid_argument("根任务树已关闭");
            }
            root = found->second.lock();
            parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
            if (!parentFailure) {
                if (const auto failure = root->tree.ValidateChildCall(
                        caller, invocation.request.requestId, TaskTimePoint::clock::now()
                    )) {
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
                if (!invocation.requesterInstanceId.empty() &&
                    (invocation.requesterInstanceId != parentTarget.nodeInstanceId ||
                     invocation.callerPluginInstanceId != parentTarget.pluginInstanceId)) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父调用实例与绑定不符");
                }
                deadline = std::min(deadline, parent.deadline);
            }
        }
        if (parentFailure) {
            Deliver(std::move(done), {std::move(*parentFailure)});
            return;
        }
        if (!m_impl->nodes.IsCurrent({parentTarget.endpoint, parentTarget.nodeInstanceId})) {
            Deliver(
                std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父执行节点代次已失效")}
            );
            return;
        }
        auto reserved = m_impl->nodes.ReserveNode(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
            invocation.maxResultBytes
        );
        if (auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            Deliver(
                std::move(done),
                {ExecutionOutcome::Failed(
                    *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                    "子任务的精确发布不可用或逻辑会话已满"
                )}
            );
            return;
        }
        call = std::make_shared<Impl::Call>(m_impl, done);
        call->root = root;
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        const auto& selectedReservation = *call->reservation;
        call->target = selectedReservation.Target();
        const auto& operation = *FindPluginOperation(call->target.descriptor.operations, invocation.request.operation);
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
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
                if (const auto failure = root->tree.ValidateChildCall(
                        caller, invocation.request.requestId, TaskTimePoint::clock::now()
                    )) {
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
                        caller, childId, invocation.request.requestId, invocation.target,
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
                    m_impl->BindCall(call, invocation, operation, deadline, &child);
                } catch (...) {
                    root->tree.DiscardUnboundTask(childId);
                    m_impl->taskRoots.erase(childId);
                    --m_impl->taskRecords;
                    throw;
                }
            }
        }
        if (parentFailure) {
            call->Complete(std::move(*parentFailure));
            return;
        }
        BoundExecution execution{
            std::move(invocation.target),
            std::move(invocation.request),
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
            {call->taskId, call->root->rootTaskId, m_impl->controlInstanceId, call->target.nodeInstanceId,
             call->target.pluginInstanceId},
            {}
        };
        m_impl->ExecuteBound(call, std::move(execution), deadline);
    } catch (const std::exception& error) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInvalidArgument, "子调用授权或派发失败：" + std::string(error.what()), {}, std::nullopt,
            call && call->WasForwarded()
        );
        if (call) {
            call->Complete(std::move(failure));
        } else {
            Deliver(std::move(done), {std::move(failure)});
        }
    }
}

void TaskCoordinator::Close()
{
    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->closed = true;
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
