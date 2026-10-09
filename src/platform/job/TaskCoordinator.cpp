
#include "TaskCoordinator.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "TaskTree.h"
#include "infra/data/ProducerDataStore.h"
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
using execution_contract::TaskScope;

ExecutionOutcome ScopeFailure(platform::TaskScopeFailure reason)
{
    if (reason == platform::TaskScopeFailure::kDeadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "根任务期限已到");
    }
    if (reason == platform::TaskScopeFailure::kCapacity || reason == platform::TaskScopeFailure::kDepth) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "任务树数量或深度容量已满");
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
            TaskScope scope{};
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
        std::unordered_set<std::string> cancelledChildren;

        Root(
            const std::string& id, const ExecutionInvocation& invocation, const PluginOperation& operation,
            std::vector<execution_contract::ExecutionTarget> dependencies, TaskTimePoint expiry
        )
            : rootTaskId(id)
            , tree(id, invocation.target, {operation.name, operation.kind}, std::move(dependencies), expiry)
            , deadline(expiry)
        {
        }

        std::optional<ExecutionOutcome> ValidateParent(const TaskScope& caller, TaskTimePoint now) const
        {
            if (auto failure = tree.ValidateCaller(caller, now)) {
                return ScopeFailure(*failure);
            }
            const auto bound = destinations.find(caller.taskId);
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
        TaskScope scope;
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
                const auto binding = root->destinations.find(scope.taskId);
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
                root->tree.CloseScope(scope);
                if (result.WasNotStarted()) {
                    const auto binding = root->destinations.find(scope.taskId);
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
        if (dataStore && invocation.request.input.IsInline() &&
            invocation.request.input.ByteSize() > data::kInlineBytes) {
            auto lifetime = std::make_shared<ExecutionDone>(done);
            if (auto failure = dataStore->Externalize(
                    invocation.request.input, controlInstanceId, deadline, std::move(lifetime), invocation.request.scope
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

    TaskScope Bind(
        Root& root, const std::string& id, const std::string& parent, std::size_t depth,
        const NodeDispatchTarget& target, const PluginOperation& operation
    )
    {
        TaskScope scope{root.rootTaskId,
                        id,
                        parent,
                        GenerateUuidV4(),
                        controlInstanceId,
                        target.nodeInstanceId,
                        target.pluginInstanceId,
                        operation.kind,
                        depth};
        if (!root.tree.SelectDestination(id, {controlInstanceId, target.nodeInstanceId, target.pluginInstanceId}) ||
            !root.tree.BindScope(scope)) {
            throw std::runtime_error("无法绑定已选择的任务目的地");
        }
        return scope;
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
    if (!admission.outputSchema || (expectedOutput && !(*admission.outputSchema == *expectedOutput))) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务容量或已预留的输出合同发生变化");
    }
    if (admission.operation) {
        const auto& operation = *admission.operation;
        if (operation.visibility != PluginOperationVisibility::kPublic || invocation.callerScope ||
            invocation.request.scope) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务只允许公开操作且不能携带作用域");
        }
        std::vector<execution_contract::ExecutionTarget> dependencies;
        for (const auto& policy : m_impl->dependencies) {
            if (policy.root.pluginId == invocation.target.pluginId &&
                policy.root.version == invocation.target.version &&
                policy.root.packageDigest == invocation.target.packageDigest) {
                dependencies = policy.dependencies;
                break;
            }
        }
        auto root = std::make_shared<Impl::Root>(jobId, invocation, operation, std::move(dependencies), deadline);
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->closed || m_impl->roots.size() >= m_impl->options.maxRootTrees ||
            m_impl->taskRecords >= m_impl->options.maxTaskRecords ||
            !m_impl->roots.emplace(jobId, std::move(root)).second) {
            return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务树准入已关闭或容量已满");
        }
        ++m_impl->taskRecords;
        TaskScope rootScope;
        rootScope.rootTaskId = jobId;
        rootScope.taskId = jobId;
        rootScope.controlInstanceId = m_impl->controlInstanceId;
        rootScope.kind = operation.kind;
        invocation.request.scope = std::move(rootScope);
        return std::nullopt;
    }
    return ExecutionOutcome::Failed(ExecutionCode::kNotFound, "根任务的精确发布已离线");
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

bool TaskCoordinator::ReportExecutionExited(const TaskScope& scope)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(scope.rootTaskId);
    if (found == m_impl->roots.end()) {
        return false;
    }
    const auto root = found->second;
    const auto binding = root->destinations.find(scope.taskId);
    if (binding == root->destinations.end() || !(binding->second.scope == scope)) {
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

bool TaskCoordinator::ReportExecutionState(const execution_contract::ExecutionState& state)
{
    if (state.progress && !execution_contract::IsValidExecutionProgress(*state.progress)) {
        return false;
    }
    NodeDispatchTarget target;
    std::optional<ExecutionCode> reason;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto root = m_impl->roots.find(state.scope.rootTaskId);
        if (root == m_impl->roots.end()) {
            return false;
        }
        const auto binding = root->second->destinations.find(state.scope.taskId);
        if (binding == root->second->destinations.end() || !(binding->second.scope == state.scope)) {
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
        return ReportExecutionExited(state.scope);
    }
    // 取消可能早于节点登记到达；后续准确状态报告再次传播，不重放执行。
    if (reason && m_impl->cancel) {
        m_impl->cancel(target, state.scope, *reason);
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
    std::vector<std::pair<NodeDispatchTarget, TaskScope>> targets;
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
                targets.emplace_back(binding.target, binding.scope);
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
    for (const auto& [target, scope] : targets) {
        if (m_impl->cancel) {
            m_impl->cancel(target, scope, reason);
        }
    }
    return true;
}

bool TaskCoordinator::CancelChild(const TaskScope& caller, const std::string& requestId)
{
    if (requestId.empty() || requestId.size() > 128) {
        return false;
    }
    std::vector<std::pair<NodeDispatchTarget, TaskScope>> targets;
    std::vector<std::shared_ptr<Impl::Call>> calls;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->roots.find(caller.rootTaskId);
        if (found == m_impl->roots.end() || found->second->ValidateParent(caller, TaskTimePoint::clock::now())) {
            return false;
        }
        auto& root = *found->second;
        const auto cancellationKey = caller.scopeId + ":" + requestId;
        if (root.cancelledChildren.count(cancellationKey) == 0 && root.cancelledChildren.size() >= 1024) {
            return false;
        }
        root.cancelledChildren.insert(cancellationKey);
        // 父Workflow关闭后不能再发起取消；控制端必须在同一同步边界封口整个子树。
        std::unordered_multimap<std::string, std::string> descendants;
        std::vector<std::string> pending;
        for (const auto& [id, binding] : root.destinations) {
            descendants.emplace(binding.scope.parentTaskId, id);
            if (binding.scope.parentTaskId == caller.taskId && binding.requestId == requestId) {
                pending.push_back(id);
            }
        }
        for (std::size_t index = 0; index < pending.size(); ++index) {
            auto& binding = root.destinations.at(pending[index]);
            const auto children = descendants.equal_range(pending[index]);
            for (auto child = children.first; child != children.second; ++child) {
                pending.push_back(child->second);
            }
            root.tree.CloseScope(binding.scope);
            if (!binding.executionExited) {
                if (!binding.stopReason) {
                    binding.stopReason = ExecutionCode::kCancelled;
                }
                targets.emplace_back(binding.target, binding.scope);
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
    for (const auto& [target, scope] : targets) {
        if (m_impl->dataStore) {
            m_impl->dataStore->CancelScope(scope);
        }
        if (m_impl->cancel) {
            m_impl->cancel(target, scope, ExecutionCode::kCancelled);
        }
    }
    return true;
}

std::optional<ExecutionOutcome> TaskCoordinator::AuthorizeExecution(
    ExecutionInvocation& metadata, std::size_t inputBytes
) const
{
    if (!metadata.request.scope || metadata.callerScope) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 scope");
    }
    const auto& scope = *metadata.request.scope;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->roots.find(scope.rootTaskId);
    if (m_impl->closed || found == m_impl->roots.end() || scope.controlInstanceId != m_impl->controlInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 scope 未由当前控制任务树绑定");
    }
    auto& root = *found->second;
    if (auto failure = root.tree.ValidateExecution(
            scope, metadata.target, {metadata.request.operation, scope.kind}, TaskTimePoint::clock::now()
        )) {
        return ScopeFailure(*failure);
    }
    const auto bound = root.destinations.find(scope.taskId);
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
    if (binding.requestId != metadata.request.requestId || !(binding.inputSchema == selection.input) ||
        inputBytes != binding.inputBytes || metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.expectedPluginInstanceId != binding.target.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding.target.endpoint, binding.target.nodeInstanceId})) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kInstanceMismatch, "执行关联、输入长度、预算或节点代次与控制绑定不符"
        );
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    return std::nullopt;
}

void TaskCoordinator::ExecuteRoot(ExecutionInvocation invocation, TaskTimePoint deadline, ExecutionDone done)
{
    std::shared_ptr<Impl::Call> call;
    bool ownsCompletion = false;
    std::optional<ExecutionOutcome> capacityFailure;
    try {
        if (!invocation.request.scope) {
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
        const auto id = invocation.request.scope->rootTaskId;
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
                call->scope = m_impl->Bind(*call->root, id, {}, 0, call->target, *operation);
                Impl::Root::Binding binding{
                    call->target,
                    invocation.request.requestId,
                    operation->input,
                    invocation.request.input.ByteSize(),
                    invocation.maxResultBytes,
                    deadline
                };
                binding.scope = call->scope;
                binding.computeCredit = operation->kind == PluginOperationKind::kCompute;
                binding.call = call;
                binding.reservation = call->reservation;
                call->root->destinations.emplace(id, std::move(binding));
                if (operation->kind == PluginOperationKind::kCompute) {
                    ++m_impl->computeInvocations;
                }
                ++call->root->activeCalls;
                call->ownsCall = true;
            }
        }
        if (capacityFailure) {
            DeliverRoot(std::move(done), std::move(*capacityFailure));
            return;
        }
        invocation.request.scope = call->scope;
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
        const auto& callerScope = invocation.callerScope;
        if (!callerScope || invocation.request.scope || !invocation.expectedPluginInstanceId.empty()) {
            Deliver(
                std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用必须只携带父作用域")}
            );
            return;
        }
        const auto caller = callerScope.value();
        std::shared_ptr<Impl::Root> root;
        NodeDispatchTarget parentTarget;
        std::optional<ExecutionOutcome> parentFailure;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            const auto found = m_impl->roots.find(caller.rootTaskId);
            if (m_impl->closed || found == m_impl->roots.end()) {
                throw std::invalid_argument("根任务树已关闭");
            }
            root = found->second;
            parentFailure = root->ValidateParent(caller, TaskTimePoint::clock::now());
            if (!parentFailure &&
                root->cancelledChildren.count(caller.scopeId + ":" + invocation.request.requestId) != 0) {
                parentFailure = ExecutionOutcome::Failed(ExecutionCode::kCancelled, "子调用在准入前已取消");
            }
            if (!parentFailure) {
                if (m_impl->taskRecords >= m_impl->options.maxTaskRecords) {
                    parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "全局任务记录容量已满");
                }
            }
            if (!parentFailure) {
                const auto& parent = root->destinations.at(caller.taskId);
                parentTarget = parent.target;
                deadline = std::min(deadline, parent.deadline);
            }
        }
        if (parentFailure) {
            Deliver(std::move(done), {std::move(*parentFailure)});
            return;
        }
        if (!m_impl->nodes.IsCurrent({parentTarget.endpoint, caller.nodeInstanceId})) {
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
            if (!parentFailure && !m_impl->nodes.IsCurrent({parentTarget.endpoint, caller.nodeInstanceId})) {
                parentFailure =
                    ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子选择期间父节点代次已失效");
            }
            if (!parentFailure && (m_impl->taskRecords >= m_impl->options.maxTaskRecords ||
                                   (operation.kind == PluginOperationKind::kCompute &&
                                    m_impl->computeInvocations >= m_impl->options.maxComputeInvocations))) {
                parentFailure = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "任务记录或Compute信用容量已满");
            }
            if (!parentFailure &&
                root->cancelledChildren.count(caller.scopeId + ":" + invocation.request.requestId) != 0) {
                parentFailure = ExecutionOutcome::Failed(ExecutionCode::kCancelled, "子选择期间调用已取消");
            }
            if (!parentFailure) {
                auto admitted = root->tree.AdmitChild(
                    caller, GenerateUuidV4(), invocation.target, {operation.name, operation.kind},
                    TaskTimePoint::clock::now()
                );
                if (auto* failure = std::get_if<platform::TaskScopeFailure>(&admitted)) {
                    throw std::invalid_argument(ScopeFailure(*failure).Message());
                }
                const auto& child = std::get<platform::ChildTaskAdmission>(admitted);
                ++m_impl->taskRecords;
                deadline = std::min(deadline, root->deadline);
                // root ID 来自已验证 caller，不能从目的地容器的迭代顺序推导。
                call->scope = {
                    caller.rootTaskId,
                    child.taskId,
                    caller.taskId,
                    GenerateUuidV4(),
                    m_impl->controlInstanceId,
                    call->target.nodeInstanceId,
                    call->target.pluginInstanceId,
                    operation.kind,
                    child.depth
                };
                if (!root->tree.SelectDestination(
                        child.taskId,
                        {m_impl->controlInstanceId, call->target.nodeInstanceId, call->target.pluginInstanceId}
                    ) ||
                    !root->tree.BindScope(call->scope)) {
                    throw std::runtime_error("无法绑定子任务目的地");
                }
                Impl::Root::Binding binding{
                    call->target,
                    invocation.request.requestId,
                    operation.input,
                    invocation.request.input.ByteSize(),
                    invocation.maxResultBytes,
                    deadline
                };
                binding.scope = call->scope;
                binding.computeCredit = operation.kind == PluginOperationKind::kCompute;
                binding.call = call;
                root->destinations.emplace(child.taskId, std::move(binding));
                if (operation.kind == PluginOperationKind::kCompute) {
                    ++m_impl->computeInvocations;
                }
                root->destinations.at(child.taskId).reservation = call->reservation;
                ++root->activeCalls;
                call->ownsCall = true;
            }
        }
        if (parentFailure) {
            Deliver(std::move(done), {std::move(*parentFailure)});
            return;
        }
        invocation.request.scope = call->scope;
        invocation.callerScope.reset();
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
