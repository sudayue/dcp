/** @file TaskTree.h
 * @brief 单个根请求的作用域、发布冻结和子任务准入，无同步或传输依赖。
 */
#ifndef DCP_PLATFORM_JOB_TASK_TREE_H
#define DCP_PLATFORM_JOB_TASK_TREE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "contracts/ExecutionContract.h"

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

    /** @brief 同一任务操作要求名称与执行种类均相同。 */
    bool operator==(const TaskOperation& other) const noexcept { return name == other.name && kind == other.kind; }
    bool operator!=(const TaskOperation& other) const noexcept { return !(*this == other); }
};

/** @brief 控制选择后冻结的真实执行目的地；节点和插件均使用不可复用进程身份。 */
struct TaskDestination
{
    std::string controlInstanceId;
    std::string nodeInstanceId;
    std::string pluginInstanceId;
};

enum class TaskScopeFailure
{
    kClosed,
    kInvalidCaller,
    kComputeCannotInvoke,
    kDeadline,
    kDepth,
    kCapacity,
    kReleaseMismatch,
    kDuplicateTask,
};

struct ChildTaskAdmission
{
    std::string taskId;
    std::string parentTaskId;
    execution_contract::ExecutionTarget target;
    std::size_t depth = 0;
};

/** @brief 外围持有一个同步边界；记录终态任务仍计入总任务数，不因完成而扩大树。
 * BindScope/CloseScope 是逻辑调用权限，不表示算法或 RPC 尾部已真实排空。
 */
class TaskTree final
{
public:
    TaskTree(
        std::string rootTaskId, execution_contract::ExecutionTarget rootRelease, TaskOperation rootOperation,
        std::vector<execution_contract::ExecutionTarget> dependencies, TaskTimePoint deadline,
        TaskTreeLimits limits = {}
    );
    /** @brief 只为已准入未派发的任务选择一次目的地；后续 scope 无权更改选择。 */
    bool SelectDestination(const std::string& taskId, TaskDestination destination);
    /** @brief 只绑定已准入且未绑定的任务；节点、插件、scope 身份由可信装配层提供。 */
    bool BindScope(const execution_contract::TaskScope& scope);
    /** @brief 完整匹配当前 scope 后关闭调用权限；旧 scope 的迟到关闭不影响新绑定。 */
    bool CloseScope(const execution_contract::TaskScope& scope);
    /** @brief 验证完整调用权限，外围在阻塞/目标选择后须再次验证。 */
    std::optional<TaskScopeFailure> ValidateCaller(const execution_contract::TaskScope& caller, TaskTimePoint now)
        const;
    /** @brief 确认执行 scope 及合同已由本树绑定；不授予派生子任务权限。 */
    std::optional<TaskScopeFailure> ValidateExecution(
        const execution_contract::TaskScope& scope, const execution_contract::ExecutionTarget& release,
        const TaskOperation& operation, TaskTimePoint now
    ) const;
    /** @brief 验证当前父作用域、期限、深度及冻结发布，成功后原子计入子任务。 */
    std::variant<ChildTaskAdmission, TaskScopeFailure> AdmitChild(
        const execution_contract::TaskScope& caller, std::string taskId,
        const execution_contract::ExecutionTarget& requestedRelease, TaskOperation operation, TaskTimePoint now
    );
    /** @brief 根取消、停止或根完成后的统一封口；不删除仍被借用的任务资源。 */
    void Close();
    std::size_t CreatedTasks() const noexcept;
    std::size_t OpenScopes() const noexcept;

private:
    std::optional<TaskScopeFailure> ValidateScope(const execution_contract::TaskScope& scope, TaskTimePoint now) const;
    struct Task
    {
        std::string parentTaskId;
        execution_contract::ExecutionTarget release;
        TaskOperation operation;
        std::size_t depth = 0;
        std::optional<execution_contract::TaskScope> scope;
        std::optional<TaskDestination> destination;
        bool closed = false;
    };

    std::string m_rootTaskId;
    TaskTimePoint m_deadline;
    TaskTreeLimits m_limits;
    std::unordered_map<std::string, execution_contract::ExecutionTarget> m_releases;
    std::unordered_map<std::string, Task> m_tasks;
    std::unordered_set<std::string> m_scopeIds;
    std::size_t m_openScopes = 0;
    bool m_closed = false;
};

}  // namespace dcp::platform
#endif  // DCP_PLATFORM_JOB_TASK_TREE_H
