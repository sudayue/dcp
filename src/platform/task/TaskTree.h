/** @file TaskTree.h
 * @brief 根请求的任务节点、冻结发布和逻辑调用权限；同步及运行资源由外围管理。
 */
#ifndef DCP_PLATFORM_TASK_TASK_TREE_H
#define DCP_PLATFORM_TASK_TASK_TREE_H

#include <chrono>
#include <cstddef>
#include <list>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "contracts/ExecutionCall.h"
#include "contracts/PluginContract.h"
#include "node/NodeTypes.h"

namespace dcp::platform {
using TaskTimePoint = std::chrono::steady_clock::time_point;
struct TaskTreeLimits
{
    std::size_t maxDepth = 8;
    std::size_t maxTasks = 1024;
};
struct TaskOperation
{
    std::string name;
    PluginOperationKind kind = PluginOperationKind::kCompute;
    bool operator==(const TaskOperation& other) const noexcept { return name == other.name && kind == other.kind; }
    bool operator!=(const TaskOperation& other) const noexcept { return !(*this == other); }
};
/** @brief 一次控制绑定的不可变描述；树、通信调用和退出附件共享同一份事实。 */
struct TaskExecutionBinding
{
    execution_contract::ExecutionAssignment assignment;
    NodeDispatchTarget target;
};
enum class TaskAdmissionFailure
{
    kClosed,
    kInvalidCaller,
    kComputeCannotInvoke,
    kDeadline,
    kDepth,
    kCapacity,
    kReleaseMismatch,
    kDuplicateTask,
    kCancelled
};
struct ChildTaskAdmission
{
    std::string taskId;
    dcp::PluginRelease target;
};
/** @brief 在外围同步边界提交的完整子任务准入请求；发布已由控制端选择。 */
struct ChildTaskRequest
{
    std::string callerTaskId;
    std::string taskId;
    std::string requestId;
    PluginRelease release;
    TaskOperation operation;
    TaskTimePoint deadline;
};
/** @brief 根任务建立时已经确定的身份、操作和期限。 */
struct RootTaskRequest
{
    std::string taskId;
    std::string requestId;
    PluginRelease release;
    TaskOperation operation;
    TaskTimePoint deadline;
};
/** @brief 节点保留至整树回收；关闭逻辑调用权限不证明算法和传输已排空。
 * 所有操作由外围同一个锁串行化；迭代器仅在树存活及该同步边界内借用。
 * 身份及关联值由生成方或协议接收边界建立，树内只维护任务关系、冻结发布、期限及容量。
 * releases 共享目录生成的已校验不可变快照；构造只核对根发布归属，不重扫所有发布。
 */
class TaskTree final
{
public:
    struct TaskNode;

private:
    using Nodes = std::list<TaskNode>;
    using Iterator = Nodes::iterator;

public:
    using ConstIterator = Nodes::const_iterator;
    struct TaskNode
    {
        /** @brief 以下读取同时适用于待绑定意图和冻结绑定，不暴露可独立修改的字段副本。 */
        const std::string& TaskId() const noexcept;
        const std::string& RequestId() const noexcept;
        const PluginRelease& Release() const noexcept;
        const std::string& OperationName() const noexcept;
        PluginOperationKind OperationKind() const noexcept;
        std::shared_ptr<const TaskExecutionBinding> Binding() const noexcept;
        TaskTimePoint deadline;  ///< 任务树逻辑期限上界，独立于每跳握手收紧后的期限。
        bool callsClosed = false;

    private:
        friend class TaskTree;
        struct PendingTask
        {
            std::string requestId;
            PluginRelease release;
            TaskOperation operation;
        };
        std::string m_taskId;  ///< 树索引的稳定身份；冻结绑定必须与此键一致。
        std::variant<PendingTask, std::shared_ptr<const TaskExecutionBinding>> m_binding;
        std::optional<Iterator> m_parent = std::nullopt;
        std::vector<Iterator> m_children;
    };
    TaskTree(RootTaskRequest root, std::shared_ptr<const PluginReleaseSnapshot> releases, TaskTreeLimits limits = {});
    TaskTree(const TaskTree&) = delete;
    TaskTree& operator=(const TaskTree&) = delete;
    TaskTree(TaskTree&&) = delete;
    TaskTree& operator=(TaskTree&&) = delete;
    /** @brief 查询只读节点；未知 ID 返回 End，不改变授权状态。 */
    ConstIterator Find(const std::string& taskId) const;
    /** @brief 遍历稳定只读节点，不分配 ID 副本；借用范围仍由外围同步边界保证。 */
    ConstIterator Begin() const noexcept;
    ConstIterator End() const noexcept;
    /** @brief 返回树所属根任务身份，借用至树销毁。 */
    const std::string& RootTaskId() const noexcept;
    /** @brief 返回根接纳时冻结的发布，未知插件正常缺失；借用不越过树寿命。 */
    const PluginRelease* FrozenRelease(const std::string& pluginId) const noexcept;
    /** @brief 只为已准入、未关闭且未绑定的任务绑定一次目的地。 */
    bool BindExecution(std::shared_ptr<const TaskExecutionBinding> binding);
    /** @brief 回滚未绑定的非根叶节点；已交付执行、具有孩子或未知身份返回 false。 */
    bool DiscardUnboundTask(const std::string& taskId);
    /** @brief 关闭已绑定任务的调用权限；根关闭同时封口整树，记录仍保留。 */
    bool CloseTask(const std::string& taskId);
    /** @brief 从记录校验已绑定的 Workflow；阻塞边界后必须再次验证。 */
    std::optional<TaskAdmissionFailure> ValidateCaller(const std::string& taskId, TaskTimePoint now) const;
    std::optional<TaskAdmissionFailure> ValidateChildCall(
        const std::string& taskId, const std::string& requestId, TaskTimePoint now
    ) const;
    /** @brief 核对当前逻辑执行权限和冻结发布、操作。 */
    std::optional<TaskAdmissionFailure> ValidateExecution(
        const std::string& taskId, const dcp::PluginRelease& release, const TaskOperation& operation, TaskTimePoint now
    ) const;
    /** @brief 校验父权限、取消记录、期限、深度和总量后原子建立孩子。 */
    std::variant<ChildTaskAdmission, TaskAdmissionFailure> AdmitChild(ChildTaskRequest request, TaskTimePoint now);
    /** @brief 关闭匹配请求的孩子及后代；同时阻止该父请求随后准入，返回全部绑定 ID。
     * 已逻辑关闭但尚未真实退出的绑定也返回，供外围继续传播取消。
     */
    std::variant<std::vector<std::string>, TaskAdmissionFailure> CancelChildCalls(
        const std::string& callerTaskId, const std::string& requestId, TaskTimePoint now
    );
    std::vector<std::string> Subtree(const std::string& taskId) const;
    void Close();
    std::size_t CreatedTasks() const noexcept;
    std::size_t OpenTasks() const noexcept;

private:
    std::optional<TaskAdmissionFailure> ValidateTask(const std::string& taskId, TaskTimePoint now) const;
    Nodes m_nodes;
    std::unordered_map<std::string, Iterator> m_tasks;
    std::shared_ptr<const PluginReleaseSnapshot> m_releases;
    std::set<std::pair<std::string, std::string>> m_cancelledCalls;
    TaskTreeLimits m_limits;
    bool m_closed = false;
};
}  // namespace dcp::platform
#endif
