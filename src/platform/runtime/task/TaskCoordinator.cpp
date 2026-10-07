#include "TaskCoordinator.h"

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "core/task/TaskTree.h"
#include "runtime/node/WorkerService.h"

namespace dcp {
namespace {
using execution_contract::ChildDone;
using execution_contract::ChildOutcome;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;
using execution_contract::TaskScope;
constexpr std::size_t kMaxRootTrees = 10000;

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
    struct Root
    {
        struct Binding
        {
            WorkerDispatchTarget target;
            std::string requestId;
            PayloadSchema inputSchema;
            std::size_t inputBytes;
            std::size_t maxResultBytes;
            JobTimePoint deadline;
        };
        std::string rootTaskId;
        platform::TaskTree tree;
        JobTimePoint deadline;
        std::unordered_map<std::string, Binding> destinations;

        Root(
            const std::string& id, const ExecutionInvocation& invocation, const PluginOperation& operation,
            std::vector<execution_contract::ExecutionTarget> dependencies, JobTimePoint expiry
        )
            : rootTaskId(id)
            , tree(id, invocation.target, {operation.name, operation.kind}, std::move(dependencies), expiry)
            , deadline(expiry)
        {
        }

        std::optional<ExecutionOutcome> ValidateParent(const TaskScope& caller, JobTimePoint now) const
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
        WorkerDispatchTarget target;
        std::optional<WorkerReservation> reservation;
        std::mutex mutex;
        ChildDone done;

        void Complete(ExecutionOutcome result)
        {
            ChildDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(owner->mutex);
                root->tree.CloseScope(scope);
            }
            Deliver(std::move(completion), {std::move(result), target.descriptor, target.pluginInstanceId});
        }
    };

    Impl(std::string id, WorkerService& service, JobExecutionPort port, std::vector<TaskDependencyPolicy> policies)
        : controlInstanceId(std::move(id))
        , nodes(service)
        , execution(std::move(port))
        , dependencies(std::move(policies))
    {
        if (!IsValidUuid(controlInstanceId) || !execution.execute) {
            throw std::invalid_argument("任务控制实例或派发端口无效");
        }
    }

    TaskScope Bind(
        Root& root, const std::string& id, const std::string& parent, std::size_t depth,
        const WorkerDispatchTarget& target, const PluginOperation& operation
    )
    {
        TaskScope scope{root.rootTaskId,
                        id,
                        parent,
                        GenerateUuidV4(),
                        controlInstanceId,
                        target.workerInstanceId,
                        target.pluginInstanceId,
                        operation.kind,
                        depth};
        if (!root.tree.SelectDestination(id, {controlInstanceId, target.workerInstanceId, target.pluginInstanceId}) ||
            !root.tree.BindScope(scope)) {
            throw std::runtime_error("无法绑定已选择的任务目的地");
        }
        return scope;
    }

    std::string controlInstanceId;
    WorkerService& nodes;
    JobExecutionPort execution;
    std::vector<TaskDependencyPolicy> dependencies;
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<Root>> roots;
    bool closed = false;
};

TaskCoordinator::TaskCoordinator(
    std::string controlInstanceId, WorkerService& nodes, JobExecutionPort execution,
    std::vector<TaskDependencyPolicy> dependencies
)
    : m_impl(std::make_shared<Impl>(std::move(controlInstanceId), nodes, std::move(execution), std::move(dependencies)))
{
}

TaskCoordinator::~TaskCoordinator() = default;

std::optional<ExecutionOutcome> TaskCoordinator::AdmitRoot(
    const std::string& jobId, ExecutionInvocation& invocation, JobTimePoint deadline
)
{
    const auto selection = execution_contract::MakePluginSelection(invocation);
    // Job 预留与任务树冻结之间目录可能变化，仍通过精确索引复核，不复制全目录。
    const auto admission =
        m_impl->nodes.CheckAdmission(selection, invocation.request.input.data.size(), invocation.maxResultBytes);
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
        if (m_impl->closed || m_impl->roots.size() >= kMaxRootTrees ||
            !m_impl->roots.emplace(jobId, std::move(root)).second) {
            return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "根任务树准入已关闭或容量已满");
        }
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
        m_impl->roots.erase(found);
    }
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
            scope, metadata.target, {metadata.request.operation, scope.kind}, JobTimePoint::clock::now()
        )) {
        return ScopeFailure(*failure);
    }
    const auto bound = root.destinations.find(scope.taskId);
    if (bound == root.destinations.end()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行目的地没有绑定");
    }
    const auto& binding = bound->second;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(binding.deadline - JobTimePoint::clock::now());
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "该任务的绑定期限已到");
    }
    const auto selection = execution_contract::MakePluginSelection(metadata);
    if (binding.requestId != metadata.request.requestId || !(binding.inputSchema == selection.input) ||
        inputBytes != binding.inputBytes || metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.expectedPluginInstanceId != binding.target.pluginInstanceId ||
        !m_impl->nodes.IsCurrent({binding.target.endpoint, binding.target.workerInstanceId})) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kInstanceMismatch, "执行关联、输入长度、预算或节点代次与控制绑定不符"
        );
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    return std::nullopt;
}

void TaskCoordinator::ExecuteRoot(
    WorkerDispatchTarget target, ExecutionInvocation invocation, JobTimePoint deadline, ExecutionDone done
)
{
    std::shared_ptr<Impl::Call> call;
    bool ownsCompletion = false;
    try {
        if (!invocation.request.scope) {
            DeliverRoot(
                std::move(done), ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "根任务缺少控制准入")
            );
            return;
        }
        call = std::make_shared<Impl::Call>();
        call->owner = m_impl;
        call->target = std::move(target);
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
            if (root == m_impl->roots.end() || m_impl->closed || deadline <= JobTimePoint::clock::now()) {
                throw std::runtime_error("根任务已关闭或期限已到");
            }
            call->root = root->second;
            deadline = std::min(deadline, call->root->deadline);
            call->scope = m_impl->Bind(*call->root, id, {}, 0, call->target, *operation);
            call->root->destinations.emplace(
                id,
                Impl::Root::Binding{
                    call->target, invocation.request.requestId, operation->input, invocation.request.input.data.size(),
                    invocation.maxResultBytes, deadline
                }
            );
        }
        invocation.request.scope = call->scope;
        invocation.expectedPluginInstanceId = call->target.pluginInstanceId;
        call->done = [done = std::move(done)](ChildOutcome result) { done(std::move(result.outcome)); };
        ownsCompletion = true;
        m_impl->execution.execute(call->target, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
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

void TaskCoordinator::InvokeChild(ExecutionInvocation invocation, JobTimePoint deadline, ChildDone done)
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
        WorkerDispatchTarget parentTarget;
        std::optional<ExecutionOutcome> parentFailure;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            const auto found = m_impl->roots.find(caller.rootTaskId);
            if (m_impl->closed || found == m_impl->roots.end()) {
                throw std::invalid_argument("根任务树已关闭");
            }
            root = found->second;
            parentFailure = root->ValidateParent(caller, JobTimePoint::clock::now());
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
        auto reserved = m_impl->nodes.ReserveWorker(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.data.size(),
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
        const auto& selectedReservation = call->reservation.emplace(std::get<WorkerReservation>(std::move(reserved)));
        call->target = selectedReservation.Target();
        const auto& operation = *FindPluginOperation(call->target.descriptor, invocation.request.operation);
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            parentFailure = root->ValidateParent(caller, JobTimePoint::clock::now());
            if (!parentFailure && !m_impl->nodes.IsCurrent({parentTarget.endpoint, caller.nodeInstanceId})) {
                parentFailure =
                    ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子选择期间父节点代次已失效");
            }
            if (!parentFailure) {
                auto admitted = root->tree.AdmitChild(
                    caller, GenerateUuidV4(), invocation.target, {operation.name, operation.kind},
                    JobTimePoint::clock::now()
                );
                if (auto* failure = std::get_if<platform::TaskScopeFailure>(&admitted)) {
                    throw std::invalid_argument(ScopeFailure(*failure).Message());
                }
                const auto& child = std::get<platform::ChildTaskAdmission>(admitted);
                deadline = std::min(deadline, root->deadline);
                // root ID 来自已验证 caller，不能从目的地容器的迭代顺序推导。
                call->scope = {
                    caller.rootTaskId,
                    child.taskId,
                    caller.taskId,
                    GenerateUuidV4(),
                    m_impl->controlInstanceId,
                    call->target.workerInstanceId,
                    call->target.pluginInstanceId,
                    operation.kind,
                    child.depth
                };
                if (!root->tree.SelectDestination(
                        child.taskId,
                        {m_impl->controlInstanceId, call->target.workerInstanceId, call->target.pluginInstanceId}
                    ) ||
                    !root->tree.BindScope(call->scope)) {
                    throw std::runtime_error("无法绑定子任务目的地");
                }
                root->destinations.emplace(
                    child.taskId,
                    Impl::Root::Binding{
                        call->target, invocation.request.requestId, operation.input,
                        invocation.request.input.data.size(), invocation.maxResultBytes, deadline
                    }
                );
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
        m_impl->execution.execute(call->target, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->closed = true;
    for (const auto& [id, root] : m_impl->roots) {
        (void)id;
        root->tree.Close();
    }
}

}  // namespace dcp
