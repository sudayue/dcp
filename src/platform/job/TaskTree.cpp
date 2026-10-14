#include "TaskTree.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "contracts/ValueFormat.h"

namespace dcp::platform {
TaskTree::TaskTree(
    std::string rootTaskId, dcp::PluginRelease rootRelease, TaskOperation rootOperation,
    std::shared_ptr<const PluginReleaseSnapshot> releases, TaskTimePoint deadline, TaskTreeLimits limits
)
    : m_releases(std::move(releases))
    , m_limits(limits)
{
    if (rootTaskId.empty() || !IsValidIdentifier(rootOperation.name) ||
        (rootOperation.kind != PluginOperationKind::kCompute && rootOperation.kind != PluginOperationKind::kWorkflow) ||
        m_limits.maxDepth > 8 || m_limits.maxTasks == 0 || m_limits.maxTasks > 1024) {
        throw std::invalid_argument("任务树根身份、深度或数量上限无效");
    }
    if (!m_releases) {
        throw std::invalid_argument("任务树缺少冻结发布快照");
    }
    for (const auto& [pluginId, release] : *m_releases) {
        if (!IsValidIdentifier(release.pluginId) || !IsValidPluginVersion(release.version) ||
            !IsCanonicalSha256(release.packageDigest) || pluginId != release.pluginId) {
            throw std::invalid_argument("任务树冻结发布身份无效");
        }
    }
    const auto* frozenRoot = FrozenRelease(rootRelease.pluginId);
    if (!frozenRoot || *frozenRoot != rootRelease) {
        throw std::invalid_argument("根发布不在冻结快照内");
    }
    TaskNode root;
    root.taskId = std::move(rootTaskId);
    root.release = std::move(rootRelease);
    root.operation = std::move(rootOperation);
    root.deadline = deadline;
    m_nodes.push_back(std::move(root));
    m_tasks.emplace(m_nodes.front().taskId, m_nodes.begin());
}
TaskTree::ConstIterator TaskTree::Find(const std::string& taskId) const
{
    const auto found = m_tasks.find(taskId);
    return found == m_tasks.end() ? m_nodes.end() : ConstIterator(found->second);
}
TaskTree::ConstIterator TaskTree::End() const noexcept
{
    return m_nodes.end();
}
TaskTree::ConstIterator TaskTree::Begin() const noexcept
{
    return m_nodes.begin();
}
const std::string& TaskTree::RootTaskId() const noexcept
{
    return m_nodes.front().taskId;
}
const PluginRelease* TaskTree::FrozenRelease(const std::string& pluginId) const noexcept
{
    const auto found = m_releases->find(pluginId);
    return found == m_releases->end() ? nullptr : &found->second;
}
bool TaskTree::BindExecution(const std::string& taskId, TaskDestination destination)
{
    const auto found = m_tasks.find(taskId);
    if (m_closed || found == m_tasks.end() || found->second->callsClosed || found->second->destination ||
        destination.controlInstanceId.empty() || destination.nodeInstanceId.empty() ||
        destination.pluginInstanceId.empty()) {
        return false;
    }
    const auto& root = m_nodes.front();
    if (found->second != m_nodes.begin() &&
        (!root.destination || root.destination->controlInstanceId != destination.controlInstanceId)) {
        return false;
    }
    found->second->destination = std::move(destination);
    return true;
}
bool TaskTree::CloseTask(const std::string& taskId)
{
    const auto found = m_tasks.find(taskId);
    if (found == m_tasks.end() || found->second->callsClosed || !found->second->destination) {
        return false;
    }
    found->second->callsClosed = true;
    if (found->second == m_nodes.begin()) {
        m_closed = true;
    }
    return true;
}
bool TaskTree::DiscardUnboundTask(const std::string& taskId)
{
    const auto found = m_tasks.find(taskId);
    if (found == m_tasks.end() || found->second == m_nodes.begin() || found->second->destination ||
        !found->second->m_children.empty()) {
        return false;
    }
    const auto task = found->second;
    const auto& parent = task->m_parent;
    if (!parent) {
        return false;
    }
    auto& siblings = (*parent)->m_children;
    siblings.erase(std::find(siblings.begin(), siblings.end(), task));
    m_tasks.erase(found);
    m_nodes.erase(task);
    return true;
}
std::optional<TaskAdmissionFailure> TaskTree::ValidateTask(const std::string& taskId, TaskTimePoint now) const
{
    if (m_closed) {
        return TaskAdmissionFailure::kClosed;
    }
    if (now >= m_nodes.front().deadline) {
        return TaskAdmissionFailure::kDeadline;
    }
    const auto node = Find(taskId);
    if (node == End() || node->callsClosed || !node->destination) {
        return TaskAdmissionFailure::kInvalidCaller;
    }
    if (now >= node->deadline) {
        return TaskAdmissionFailure::kDeadline;
    }
    return std::nullopt;
}
std::optional<TaskAdmissionFailure> TaskTree::ValidateCaller(const std::string& taskId, TaskTimePoint now) const
{
    if (const auto failure = ValidateTask(taskId, now)) {
        return failure;
    }
    if (Find(taskId)->operation.kind != PluginOperationKind::kWorkflow) {
        return TaskAdmissionFailure::kComputeCannotInvoke;
    }
    return std::nullopt;
}
std::optional<TaskAdmissionFailure> TaskTree::ValidateChildCall(
    const std::string& taskId, const std::string& requestId, TaskTimePoint now
) const
{
    if (const auto failure = ValidateCaller(taskId, now)) {
        return failure;
    }
    if (!IsValidRequestId(requestId)) {
        return TaskAdmissionFailure::kInvalidCaller;
    }
    if (m_cancelledCalls.count({taskId, requestId}) != 0) {
        return TaskAdmissionFailure::kCancelled;
    }
    return std::nullopt;
}
std::optional<TaskAdmissionFailure> TaskTree::ValidateExecution(
    const std::string& taskId, const dcp::PluginRelease& release, const TaskOperation& operation, TaskTimePoint now
) const
{
    if (const auto failure = ValidateTask(taskId, now)) {
        return failure;
    }
    const auto node = Find(taskId);
    if (node->release != release || node->operation != operation) {
        return TaskAdmissionFailure::kReleaseMismatch;
    }
    return std::nullopt;
}
std::variant<ChildTaskAdmission, TaskAdmissionFailure> TaskTree::AdmitChild(
    const std::string& callerTaskId, std::string taskId, std::string requestId,
    const dcp::PluginRelease& requestedRelease, TaskOperation operation, TaskTimePoint deadline, TaskTimePoint now
)
{
    if (const auto failure = ValidateChildCall(callerTaskId, requestId, now)) {
        return *failure;
    }
    const auto parent = m_tasks.at(callerTaskId);
    std::size_t depth = 1;
    auto ancestor = parent->m_parent;
    while (ancestor) {
        ++depth;
        ancestor = (*ancestor)->m_parent;
    }
    if (depth > m_limits.maxDepth) {
        return TaskAdmissionFailure::kDepth;
    }
    if (m_nodes.size() >= m_limits.maxTasks) {
        return TaskAdmissionFailure::kCapacity;
    }
    const auto* frozen = FrozenRelease(requestedRelease.pluginId);
    if (!frozen || (!requestedRelease.version.empty() && requestedRelease.version != frozen->version) ||
        (!requestedRelease.packageDigest.empty() && requestedRelease.packageDigest != frozen->packageDigest) ||
        !IsValidIdentifier(operation.name) ||
        (operation.kind != PluginOperationKind::kCompute && operation.kind != PluginOperationKind::kWorkflow)) {
        return TaskAdmissionFailure::kReleaseMismatch;
    }
    if (taskId.empty() || m_tasks.count(taskId) != 0) {
        return TaskAdmissionFailure::kDuplicateTask;
    }
    deadline = std::min(deadline, parent->deadline);
    if (deadline <= now) {
        return TaskAdmissionFailure::kDeadline;
    }
    ChildTaskAdmission admitted{taskId, *frozen};
    TaskNode node;
    node.taskId = std::move(taskId);
    node.requestId = std::move(requestId);
    node.release = *frozen;
    node.operation = std::move(operation);
    node.deadline = deadline;
    node.m_parent = parent;
    parent->m_children.reserve(parent->m_children.size() + 1);
    m_nodes.push_back(std::move(node));
    const auto child = std::prev(m_nodes.end());
    try {
        m_tasks.emplace(child->taskId, child);
    } catch (...) {
        m_nodes.erase(child);
        throw;
    }
    parent->m_children.push_back(child);
    return admitted;
}
std::vector<std::string> TaskTree::Subtree(const std::string& taskId) const
{
    const auto found = m_tasks.find(taskId);
    if (found == m_tasks.end()) {
        return {};
    }
    std::vector<Iterator> pending{found->second};
    std::vector<std::string> result;
    for (std::size_t index = 0; index < pending.size(); ++index) {
        const auto node = pending[index];
        result.push_back(node->taskId);
        pending.insert(pending.end(), node->m_children.begin(), node->m_children.end());
    }
    return result;
}
std::variant<std::vector<std::string>, TaskAdmissionFailure> TaskTree::CancelChildCalls(
    const std::string& callerTaskId, const std::string& requestId, TaskTimePoint now
)
{
    if (const auto failure = ValidateCaller(callerTaskId, now)) {
        return *failure;
    }
    if (!IsValidRequestId(requestId)) {
        return TaskAdmissionFailure::kInvalidCaller;
    }
    const auto key = std::make_pair(callerTaskId, requestId);
    if (m_cancelledCalls.count(key) == 0 && m_cancelledCalls.size() >= 1024) {
        return TaskAdmissionFailure::kCapacity;
    }
    std::vector<std::string> pending;
    for (const auto child : m_tasks.at(callerTaskId)->m_children) {
        if (child->requestId == requestId) {
            auto descendants = Subtree(child->taskId);
            pending.insert(pending.end(), descendants.begin(), descendants.end());
        }
    }
    std::vector<std::string> bound;
    bound.reserve(pending.size());
    for (const auto& id : pending) {
        if (m_tasks.at(id)->destination) {
            bound.push_back(id);
        }
    }
    m_cancelledCalls.insert(key);
    for (const auto& id : pending) {
        m_tasks.at(id)->callsClosed = true;
    }
    return bound;
}
void TaskTree::Close()
{
    m_closed = true;
}
std::size_t TaskTree::CreatedTasks() const noexcept
{
    return m_nodes.size();
}
std::size_t TaskTree::OpenTasks() const noexcept
{
    return static_cast<std::size_t>(std::count_if(m_nodes.begin(), m_nodes.end(), [](const TaskNode& node) {
        return node.destination && !node.callsClosed;
    }));
}
}  // namespace dcp::platform
