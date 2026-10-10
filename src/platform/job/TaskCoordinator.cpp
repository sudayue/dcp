
#include "TaskCoordinator.h"

#include <algorithm>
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
using execution_contract::ChildDone;
using execution_contract::ChildOutcome;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionInvocation;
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

void Deliver(ChildDone done, ChildOutcome result) noexcept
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
            NodeDispatchTarget target;
            std::string requestId;
            PayloadSchema inputSchema;
            std::size_t inputBytes;
            std::size_t maxResultBytes;
            TaskTimePoint deadline;
            std::string taskId{};
            bool executionExited = false;
            bool transportDrained = false;
            bool computeCredit = false;
            std::weak_ptr<Call> call{};
            std::optional<ExecutionCode> stopReason = std::nullopt;
            std::shared_ptr<NodeReservation> reservation{};
            std::optional<execution_contract::ExecutionProgress> progress = std::nullopt;
            std::optional<execution_contract::ExecutionPhase> observedPhase = std::nullopt;
        };
        std::string rootTaskId;
        platform::TaskTree tree;
        TaskTimePoint deadline;
        std::unordered_map<std::string, Binding> destinations;
        std::size_t activeCalls = 0;
        bool finished = false;

        Root(
            const std::string& id, const ExecutionInvocation& invocation, const PluginOperation& operation,
            std::vector<execution_contract::ExecutionTarget> dependencies, TaskTimePoint expiry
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
        ChildDone done;
        bool ownsCall = false;
        bool notified = false;

        ~Call()
        {
            if (ownsCall) {
                // 先销毁完成闭包和预留，再归还调用尾部；根封口不能越过这些借用。
                done = {};
                reservation.reset();
                std::lock_guard<std::mutex> lock(owner->mutex);
                --root->activeCalls;
                const auto binding = root->destinations.find(taskId);
                if (binding != root->destinations.end()) {
                    binding->second.transportDrained = true;
                    owner->ReleaseCompute(binding->second);
                }
                owner->ReclaimRoot(*root);
            }
        }

        void Complete(ExecutionOutcome result)
        {
            ChildDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!notified) {
                    completion = done;
                    notified = true;
                }
            }
            {
                std::lock_guard<std::mutex> lock(owner->mutex);
                root->tree.CloseTask(taskId);
                if (result.WasNotStarted()) {
                    const auto binding = root->destinations.find(taskId);
                    if (binding != root->destinations.end()) {
                        binding->second.executionExited = true;
                    }
                }
            }
            if (!completion) {
                return;
            }
            // 完成捕获仍由 Call 保留到真实传输尾部；迟到的未启动证明只更新退出事实。
            if (result.Code() == ExecutionCode::kTransportFailure ||
                result.Code() == ExecutionCode::kInstanceMismatch) {
                try {
                    owner->nodes.InvalidateSession(target);
                } catch (...) {
                    ERRLOG("节点失效通知异常，继续交付任务结果");
                }
            }
            Deliver(std::move(completion), {std::move(result), target.descriptor, target.pluginInstanceId});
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

    void ExecuteBound(
        NodeDispatchTarget target, ExecutionInvocation invocation, TaskTimePoint deadline, ExecutionDone done
    )
    {
        if (!invocation.request.taskId) {
            done(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "任务派发缺少已绑定身份"));
            return;
        }
        if (dataStore && invocation.request.input.IsInline() &&
            invocation.request.input.ByteSize() > data::kInlineBytes) {
            auto lifetime = std::make_shared<ExecutionDone>(done);
            if (auto failure = dataStore->Externalize(
                    invocation.request.input, controlInstanceId, deadline, std::move(lifetime),
                    data::DataOrigin{invocation.request.rootTaskId, *invocation.request.taskId}
                )) {
                done(
                    ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "任务输入数据发布失败：" + failure->message)
                );
                return;
            }
        }
        execution.execute(std::move(target), std::move(invocation), deadline, std::move(done));
    }

    void ReclaimRoot(const Root& root)
    {
        if (!root.finished || root.activeCalls != 0 ||
            std::any_of(root.destinations.begin(), root.destinations.end(), [](const auto& entry) {
                return !entry.second.executionExited;
            })) {
            return;
        }
        taskRecords -= root.tree.CreatedTasks();
        for (const auto& id : root.tree.Subtree(root.rootTaskId)) {
            taskRoots.erase(id);
        }
        roots.erase(root.rootTaskId);
        condition.notify_all();
    }

    void ReleaseCompute(Root::Binding& binding)
    {
        if (binding.executionExited && binding.transportDrained) {
            binding.reservation.reset();
        }
        if (binding.computeCredit && binding.executionExited && binding.transportDrained) {
            binding.computeCredit = false;
            --computeInvocations;
        }
    }

    // 调用方持有账本锁并完成各自准入；子任务身份来自已接纳结果，缺失时绑定根任务。
    // taskId、预留和计数作为同一次接管安装，之后由 Call 的真实尾部与退出报告共同归还。
    void BindCall(
        const std::shared_ptr<Call>& call, const ExecutionInvocation& invocation, const PluginOperation& operation,
        TaskTimePoint deadline, const platform::ChildTaskAdmission* child = nullptr
    )
    {
        auto& root = *call->root;
        const auto& target = call->target;
        const std::string taskId = child ? child->taskId : root.rootTaskId;
        const auto task = root.tree.Find(taskId);
        const execution_contract::ExecutionTarget selectedRelease{
            target.descriptor.pluginId, target.descriptor.version, target.descriptor.packageDigest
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
        binding.computeCredit = operation.kind == PluginOperationKind::kCompute;
        binding.call = call;
        binding.reservation = call->reservation;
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

NodeAdmission TaskCoordinator::InspectRoot(const ExecutionInvocation& invocation) const
{
    return m_impl->nodes.CheckAdmission(
        execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
        invocation.maxResultBytes
    );
}

std::optional<ExecutionOutcome> TaskCoordinator::AdmitRoot(
    const std::string& jobId, ExecutionInvocation& invocation, TaskTimePoint deadline,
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
    if (operation->visibility != PluginOperationVisibility::kPublic || invocation.callerTaskId ||
        invocation.request.taskId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务只允许公开操作且不能携带作用域");
    }
    std::vector<execution_contract::ExecutionTarget> dependencies;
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->taskRoots.find(taskId);
    if (found == m_impl->taskRoots.end()) {
        return false;
    }
    const auto root = found->second.lock();
    const auto binding = root->destinations.find(taskId);
    if (binding == root->destinations.end() || binding->second.taskId != taskId) {
        return false;
    }
    binding->second.executionExited = true;
    binding->second.observedPhase = execution_contract::ExecutionPhase::kDrained;
    m_impl->ReleaseCompute(binding->second);
    m_impl->ReclaimRoot(*root);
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
            if (!binding.executionExited) {
                ++result.awaitingExecutionExit;
                if (!binding.observedPhase) {
                    ++result.unknownExecutions;
                } else if (binding.observedPhase == execution_contract::ExecutionPhase::kReturned) {
                    ++result.returnedExecutions;
                }
                if (binding.stopReason) {
                    ++result.cancellingExecutions;
                }
            }
        }
    }
    return result;
}

bool TaskCoordinator::WaitDrained(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    return m_impl->condition.wait_for(lock, timeout, [this] { return m_impl->roots.empty(); });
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
    return binding->second.progress;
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
        if (!binding->second.executionExited &&
            (!binding->second.observedPhase ||
             binding->second.observedPhase == execution_contract::ExecutionPhase::kAccepted ||
             state.phase == execution_contract::ExecutionPhase::kDrained)) {
            binding->second.observedPhase = state.phase;
        }
        if (state.progress && execution_contract::IsNewerExecutionProgress(*state.progress, binding->second.progress)) {
            binding->second.progress = state.progress;
        }
        reason = binding->second.stopReason;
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
            if (!binding.executionExited) {
                if (!binding.stopReason) {
                    binding.stopReason = reason;
                }
                targets.emplace_back(binding.target, binding.taskId);
                if (auto call = binding.call.lock()) {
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
            if (!binding.executionExited) {
                if (!binding.stopReason) {
                    binding.stopReason = ExecutionCode::kCancelled;
                }
                targets.emplace_back(binding.target, binding.taskId);
                if (auto call = binding.call.lock()) {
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

std::optional<ExecutionOutcome> TaskCoordinator::AuthorizeExecution(
    ExecutionInvocation& metadata, std::size_t inputBytes
) const
{
    if (!metadata.request.taskId || metadata.callerTaskId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto& taskId = *metadata.request.taskId;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->taskRoots.find(taskId);
    if (m_impl->closed || found == m_impl->taskRoots.end() ||
        metadata.expectedControlInstanceId != m_impl->controlInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 taskId 未由当前控制任务树绑定");
    }
    auto& root = *found->second.lock();
    if (auto failure = root.tree.ValidateExecution(
            taskId, metadata.target, {metadata.request.operation, root.tree.Find(taskId)->operation.kind},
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
    const auto selection = execution_contract::MakePluginSelection(metadata);
    if (binding.requestId != metadata.request.requestId || binding.inputSchema != selection.input ||
        inputBytes != binding.inputBytes || metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.request.rootTaskId != root.rootTaskId ||
        metadata.expectedNodeInstanceId != binding.target.nodeInstanceId ||
        (!metadata.requesterInstanceId.empty() && metadata.requesterInstanceId != binding.target.nodeInstanceId) ||
        metadata.expectedPluginInstanceId != binding.target.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding.target.endpoint, binding.target.nodeInstanceId})) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kInstanceMismatch, "执行关联、输入长度、预算或节点代次与控制绑定不符"
        );
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    return std::nullopt;
}

void TaskCoordinator::ExecuteRoot(
    const std::string& jobId, ExecutionInvocation invocation, TaskTimePoint deadline, ExecutionDone done
)
{
    std::shared_ptr<Impl::Call> call;
    bool ownsCompletion = false;
    std::optional<ExecutionOutcome> capacityFailure;
    try {
        if (jobId.empty() || invocation.request.taskId || invocation.callerTaskId) {
            DeliverRoot(
                std::move(done), ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务缺少控制准入")
            );
            return;
        }
        call = std::make_shared<Impl::Call>();
        call->owner = m_impl;
        auto reserved = m_impl->nodes.ReserveNode(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
            invocation.maxResultBytes
        );
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            DeliverRoot(
                std::move(done),
                ExecutionOutcome::Rejected(
                    *failure == ReserveFailure::kNotFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                    "根任务的精确发布不可用或逻辑会话已满"
                )
            );
            return;
        }
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        call->target = call->reservation->Target();
        const auto& id = jobId;
        const auto* operation = FindPluginOperation(call->target.descriptor, invocation.request.operation);
        if (!operation ||
            !MatchesPlugin(call->target.descriptor, execution_contract::MakePluginSelection(invocation))) {
            DeliverRoot(std::move(done), ExecutionOutcome::Failed(ExecutionCode::kNotFound, "根任务派发合同不符"));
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
            DeliverRoot(std::move(done), std::move(*capacityFailure));
            return;
        }
        invocation.request.taskId = call->taskId;
        invocation.request.rootTaskId = call->root->rootTaskId;
        invocation.expectedControlInstanceId = m_impl->controlInstanceId;
        invocation.expectedNodeInstanceId = call->target.nodeInstanceId;
        invocation.expectedPluginInstanceId = call->target.pluginInstanceId;
        call->done = [done = std::move(done)](ChildOutcome result) { done(std::move(result.outcome)); };
        ownsCompletion = true;
        m_impl->ExecuteBound(call->target, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
            call->Complete(std::move(outcome));
        });
    } catch (const std::exception& error) {
        auto failure =
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "根任务绑定或派发异常：" + std::string(error.what()));
        if (ownsCompletion) {
            call->Complete(std::move(failure));
        } else {
            DeliverRoot(std::move(done), std::move(failure));
        }
    }
}

void TaskCoordinator::InvokeChild(ExecutionInvocation invocation, TaskTimePoint deadline, ChildDone done)
{
    std::shared_ptr<Impl::Call> call;
    bool ownsCompletion = false;
    try {
        const auto& callerTaskId = invocation.callerTaskId;
        if (!callerTaskId || invocation.request.taskId || !invocation.expectedPluginInstanceId.empty()) {
            Deliver(
                std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用必须只携带父作用域")}
            );
            return;
        }
        const auto caller = callerTaskId.value();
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
        call = std::make_shared<Impl::Call>();
        call->owner = m_impl;
        call->root = root;
        call->reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        const auto& selectedReservation = *call->reservation;
        call->target = selectedReservation.Target();
        const auto& operation = *FindPluginOperation(call->target.descriptor, invocation.request.operation);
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
                        throw std::invalid_argument(AdmissionFailure(*failure).Message());
                    }
                } catch (...) {
                    m_impl->taskRoots.erase(childId);
                    throw;
                }
                const auto& child = std::get<platform::ChildTaskAdmission>(admitted);
                ++m_impl->taskRecords;
                deadline = std::min(deadline, root->deadline);
                m_impl->BindCall(call, invocation, operation, deadline, &child);
            }
        }
        if (parentFailure) {
            Deliver(std::move(done), {std::move(*parentFailure)});
            return;
        }
        invocation.request.taskId = call->taskId;
        invocation.callerTaskId.reset();
        invocation.request.rootTaskId = call->root->rootTaskId;
        invocation.expectedControlInstanceId = m_impl->controlInstanceId;
        invocation.expectedNodeInstanceId = call->target.nodeInstanceId;
        invocation.expectedPluginInstanceId = call->target.pluginInstanceId;
        call->done = std::move(done);
        ownsCompletion = true;
        m_impl->ExecuteBound(call->target, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
            call->Complete(std::move(outcome));
        });
    } catch (const std::exception& error) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInvalidArgument, "子调用授权或派发失败：" + std::string(error.what())
        );
        if (ownsCompletion) {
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
