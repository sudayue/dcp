
#include "TaskTree.h"

#include <stdexcept>
#include <utility>

namespace dcp::platform {

TaskTree::TaskTree(
    std::string rootTaskId, execution_contract::ExecutionTarget rootRelease, TaskOperation rootOperation,
    std::vector<execution_contract::ExecutionTarget> dependencies, TaskTimePoint deadline, TaskTreeLimits limits
)
    : m_rootTaskId(std::move(rootTaskId))
    , m_deadline(deadline)
    , m_limits(limits)
{
    if (m_rootTaskId.empty() || !IsValidPluginId(rootOperation.name) ||
        (rootOperation.kind != PluginOperationKind::kCompute && rootOperation.kind != PluginOperationKind::kWorkflow) ||
        m_limits.maxDepth > 8 || m_limits.maxTasks == 0 || m_limits.maxTasks > 1024) {
        throw std::invalid_argument("任务树根身份、深度或数量上限无效");
    }
    dependencies.push_back(rootRelease);
    for (auto& release : dependencies) {
        if (!IsValidPluginId(release.pluginId) || !IsValidPluginVersion(release.version) ||
            !IsValidPackageDigest(release.packageDigest)) {
            throw std::invalid_argument("任务树冻结发布身份无效");
        }
        const auto [found, inserted] = m_releases.emplace(release.pluginId, release);
        if (!inserted &&
            (found->second.version != release.version || found->second.packageDigest != release.packageDigest)) {
            throw std::invalid_argument("任务树依赖存在同插件的发布冲突");
        }
    }
    m_tasks.emplace(
        m_rootTaskId, Task{{}, std::move(rootRelease), std::move(rootOperation), 0, std::nullopt, std::nullopt, false}
    );
}

bool TaskTree::SelectDestination(const std::string& taskId, TaskDestination destination)
{
    const auto found = m_tasks.find(taskId);
    if (m_closed || found == m_tasks.end() || found->second.closed || found->second.destination ||
        destination.controlInstanceId.empty() || destination.nodeInstanceId.empty() ||
        destination.pluginInstanceId.empty()) {
        return false;
    }
    found->second.destination = std::move(destination);
    return true;
}

bool TaskTree::BindScope(const execution_contract::TaskScope& scope)
{
    const auto found = m_tasks.find(scope.taskId);
    if (m_closed || found == m_tasks.end() || found->second.scope || found->second.closed ||
        scope.rootTaskId != m_rootTaskId || scope.parentTaskId != found->second.parentTaskId ||
        scope.depth != found->second.depth || scope.scopeId.empty() || scope.controlInstanceId.empty() ||
        scope.nodeInstanceId.empty() || scope.pluginInstanceId.empty() ||
        m_scopeIds.find(scope.scopeId) != m_scopeIds.end() ||
        (scope.kind != PluginOperationKind::kCompute && scope.kind != PluginOperationKind::kWorkflow)) {
        return false;
    }
    const auto& destination = found->second.destination;
    if (!destination || scope.kind != found->second.operation.kind ||
        scope.controlInstanceId != destination->controlInstanceId ||
        scope.nodeInstanceId != destination->nodeInstanceId ||
        scope.pluginInstanceId != destination->pluginInstanceId) {
        return false;
    }
    if (scope.depth != 0) {
        const auto& root = m_tasks.at(m_rootTaskId);
        if (!root.scope || root.scope->controlInstanceId != scope.controlInstanceId) {
            return false;
        }
    }
    // 先准备可抛异常的副本与 nonce 索引，之后移动绑定和更新计数不会抛异常。
    auto prepared = scope;
    m_scopeIds.insert(scope.scopeId);
    found->second.scope = std::move(prepared);
    ++m_openScopes;
    return true;
}

bool TaskTree::CloseScope(const execution_contract::TaskScope& scope)
{
    const auto found = m_tasks.find(scope.taskId);
    if (found == m_tasks.end()) {
        return false;
    }
    auto& task = found->second;
    if (task.closed || !task.scope || !(*task.scope == scope)) {
        return false;
    }
    task.closed = true;
    --m_openScopes;
    if (scope.taskId == m_rootTaskId) {
        m_closed = true;
    }
    return true;
}

std::optional<TaskScopeFailure> TaskTree::ValidateScope(const execution_contract::TaskScope& caller, TaskTimePoint now)
    const
{
    if (m_closed) {
        return TaskScopeFailure::kClosed;
    }
    if (now >= m_deadline) {
        return TaskScopeFailure::kDeadline;
    }
    const auto parent = m_tasks.find(caller.taskId);
    if (parent == m_tasks.end()) {
        return TaskScopeFailure::kInvalidCaller;
    }
    const auto& task = parent->second;
    if (task.closed || !task.scope || !(*task.scope == caller)) {
        return TaskScopeFailure::kInvalidCaller;
    }
    return std::nullopt;
}

std::optional<TaskScopeFailure> TaskTree::ValidateCaller(const execution_contract::TaskScope& caller, TaskTimePoint now)
    const
{
    if (auto failure = ValidateScope(caller, now)) {
        return failure;
    }
    if (caller.kind != PluginOperationKind::kWorkflow) {
        return TaskScopeFailure::kComputeCannotInvoke;
    }
    return std::nullopt;
}

std::optional<TaskScopeFailure> TaskTree::ValidateExecution(
    const execution_contract::TaskScope& scope, const execution_contract::ExecutionTarget& release,
    const TaskOperation& operation, TaskTimePoint now
) const
{
    if (auto failure = ValidateScope(scope, now)) {
        return failure;
    }
    const auto& task = m_tasks.at(scope.taskId);
    if (task.release.pluginId != release.pluginId || task.release.version != release.version ||
        task.release.packageDigest != release.packageDigest || task.operation.name != operation.name ||
        task.operation.kind != operation.kind) {
        return TaskScopeFailure::kReleaseMismatch;
    }
    return std::nullopt;
}

std::variant<ChildTaskAdmission, TaskScopeFailure> TaskTree::AdmitChild(
    const execution_contract::TaskScope& caller, std::string taskId,
    const execution_contract::ExecutionTarget& requestedRelease, TaskOperation operation, TaskTimePoint now
)
{
    if (auto failure = ValidateCaller(caller, now)) {
        return *failure;
    }
    if (caller.depth >= m_limits.maxDepth) {
        return TaskScopeFailure::kDepth;
    }
    if (m_tasks.size() >= m_limits.maxTasks) {
        return TaskScopeFailure::kCapacity;
    }
    const auto frozen = m_releases.find(requestedRelease.pluginId);
    if (frozen == m_releases.end() ||
        (!requestedRelease.version.empty() && requestedRelease.version != frozen->second.version) ||
        (!requestedRelease.packageDigest.empty() && requestedRelease.packageDigest != frozen->second.packageDigest)) {
        return TaskScopeFailure::kReleaseMismatch;
    }
    if (taskId.empty() || m_tasks.find(taskId) != m_tasks.end()) {
        return TaskScopeFailure::kDuplicateTask;
    }
    if (!IsValidPluginId(operation.name) ||
        (operation.kind != PluginOperationKind::kCompute && operation.kind != PluginOperationKind::kWorkflow)) {
        return TaskScopeFailure::kReleaseMismatch;
    }
    ChildTaskAdmission admitted{taskId, caller.taskId, frozen->second, caller.depth + 1};
    m_tasks.emplace(
        std::move(taskId),
        Task{caller.taskId, frozen->second, std::move(operation), admitted.depth, std::nullopt, std::nullopt, false}
    );
    return admitted;
}

void TaskTree::Close()
{
    m_closed = true;
}

std::size_t TaskTree::CreatedTasks() const noexcept
{
    return m_tasks.size();
}

std::size_t TaskTree::OpenScopes() const noexcept
{
    return m_openScopes;
}

}  // namespace dcp::platform
