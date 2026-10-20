#include "TaskTree.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace dcp::platform {
const std::string& TaskTree::TaskNode::TaskId() const noexcept
{
    return m_taskId;
}
const std::string& TaskTree::TaskNode::RequestId() const noexcept
{
    if (const auto* pending = std::get_if<PendingTask>(&m_binding)) {
        return pending->requestId;
    }
    return std::get<std::shared_ptr<const TaskExecutionBinding>>(m_binding)->assignment.requestId;
}
const PluginRelease& TaskTree::TaskNode::Release() const noexcept
{
    if (const auto* pending = std::get_if<PendingTask>(&m_binding)) {
        return pending->release;
    }
    return std::get<std::shared_ptr<const TaskExecutionBinding>>(m_binding)->assignment.selection.release;
}
const std::string& TaskTree::TaskNode::OperationName() const noexcept
{
    if (const auto* pending = std::get_if<PendingTask>(&m_binding)) {
        return pending->operation.name;
    }
    return std::get<std::shared_ptr<const TaskExecutionBinding>>(m_binding)->target.operation.operation.name;
}
PluginOperationKind TaskTree::TaskNode::OperationKind() const noexcept
{
    if (const auto* pending = std::get_if<PendingTask>(&m_binding)) {
        return pending->operation.kind;
    }
    return std::get<std::shared_ptr<const TaskExecutionBinding>>(m_binding)->target.operation.operation.kind;
}
std::shared_ptr<const TaskExecutionBinding> TaskTree::TaskNode::Binding() const noexcept
{
    if (const auto* binding = std::get_if<std::shared_ptr<const TaskExecutionBinding>>(&m_binding)) {
        return *binding;
    }
    return {};
}

TaskTree::TaskTree(
    RootTaskRequest request, std::shared_ptr<const PluginReleaseSnapshot> releases, TaskTreeLimits limits
)
    : m_releases(std::move(releases))
    , m_limits(limits)
{
    if (request.taskId.empty() ||
        (request.operation.kind != PluginOperationKind::kCompute &&
         request.operation.kind != PluginOperationKind::kWorkflow) ||
        m_limits.maxDepth > 8 || m_limits.maxTasks == 0 || m_limits.maxTasks > 1024) {
        throw std::invalid_argument("任务树根身份、深度或数量上限无效");
    }
    if (!m_releases) {
        throw std::invalid_argument("任务树缺少冻结发布快照");
    }
    const auto* frozenRoot = FrozenRelease(request.release.pluginId);
    if (!frozenRoot || *frozenRoot != request.release) {
        throw std::invalid_argument("根发布不在冻结快照内");
    }
    TaskNode root;
    root.m_taskId = std::move(request.taskId);
    root.m_binding =
        TaskNode::PendingTask{std::move(request.requestId), std::move(request.release), std::move(request.operation)};
    root.deadline = request.deadline;
    m_nodes.push_back(std::move(root));
    m_tasks.emplace(m_nodes.front().TaskId(), m_nodes.begin());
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
    return m_nodes.front().TaskId();
}
const PluginRelease* TaskTree::FrozenRelease(const std::string& pluginId) const noexcept
{
    const auto found = m_releases->find(pluginId);
    return found == m_releases->end() ? nullptr : &found->second;
}
bool TaskTree::BindExecution(std::shared_ptr<const TaskExecutionBinding> binding)
{
    if (!binding) {
        return false;
    }
    const auto& assignment = binding->assignment;
    const auto& destination = assignment.binding;
    const auto& target = binding->target;
    const auto found = m_tasks.find(destination.taskId);
    if (m_closed || found == m_tasks.end() || found->second->callsClosed || found->second->Binding() ||
        destination.controlInstanceId.empty() || destination.nodeInstanceId.empty() ||
        destination.pluginInstanceId.empty() || destination.rootTaskId != RootTaskId()) {
        return false;
    }
    const auto& pending = *found->second;
    if (assignment.requestId != pending.RequestId() || assignment.selection.release != pending.Release() ||
        assignment.selection.operation != pending.OperationName() || target.release != pending.Release() ||
        target.operation.operation.name != pending.OperationName() ||
        target.operation.operation.kind != pending.OperationKind() ||
        target.nodeInstanceId != destination.nodeInstanceId ||
        target.pluginInstanceId != destination.pluginInstanceId) {
        return false;
    }
    const auto root = m_nodes.front().Binding();
    if (found->second != m_nodes.begin() &&
        (!root || root->assignment.binding.controlInstanceId != destination.controlInstanceId)) {
        return false;
    }
    // 所有分配由调用方在发布前完成；这里只用无抛共享指针接管并销毁待绑定意图。
    found->second->m_binding.emplace<std::shared_ptr<const TaskExecutionBinding>>(std::move(binding));
    return true;
}
bool TaskTree::CloseTask(const std::string& taskId)
{
    const auto found = m_tasks.find(taskId);
    if (found == m_tasks.end() || found->second->callsClosed || !found->second->Binding()) {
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
    if (found == m_tasks.end() || found->second == m_nodes.begin() || found->second->Binding() ||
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
    if (node == End() || node->callsClosed || !node->Binding()) {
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
    if (Find(taskId)->OperationKind() != PluginOperationKind::kWorkflow) {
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
    if (node->Release() != release || node->OperationName() != operation.name ||
        node->OperationKind() != operation.kind) {
        return TaskAdmissionFailure::kReleaseMismatch;
    }
    return std::nullopt;
}
std::variant<ChildTaskAdmission, TaskAdmissionFailure> TaskTree::AdmitChild(ChildTaskRequest request, TaskTimePoint now)
{
    const auto& callerTaskId = request.callerTaskId;
    auto& taskId = request.taskId;
    auto& requestId = request.requestId;
    const auto& requestedRelease = request.release;
    auto& operation = request.operation;
    auto deadline = request.deadline;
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
    if (!frozen || requestedRelease != *frozen ||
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
    node.m_taskId = std::move(taskId);
    node.m_binding = TaskNode::PendingTask{std::move(requestId), *frozen, std::move(operation)};
    node.deadline = deadline;
    node.m_parent = parent;
    parent->m_children.reserve(parent->m_children.size() + 1);
    m_nodes.push_back(std::move(node));
    const auto child = std::prev(m_nodes.end());
    try {
        m_tasks.emplace(child->TaskId(), child);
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
        result.push_back(node->TaskId());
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
    const auto key = std::make_pair(callerTaskId, requestId);
    if (m_cancelledCalls.count(key) == 0 && m_cancelledCalls.size() >= 1024) {
        return TaskAdmissionFailure::kCapacity;
    }
    std::vector<std::string> pending;
    for (const auto child : m_tasks.at(callerTaskId)->m_children) {
        if (child->RequestId() == requestId) {
            auto descendants = Subtree(child->TaskId());
            pending.insert(pending.end(), descendants.begin(), descendants.end());
        }
    }
    std::vector<std::string> bound;
    bound.reserve(pending.size());
    for (const auto& id : pending) {
        if (m_tasks.at(id)->Binding()) {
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
        return node.Binding() && !node.callsClosed;
    }));
}
}  // namespace dcp::platform
