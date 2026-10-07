/** @file TaskTree.h
 * @brief 单个根请求的作用域、发布冻结和子任务准入，无同步或传输依赖。
 */
#ifndef DCP_PLATFORM_CORE_TASK_TASK_TREE_H
#define DCP_PLATFORM_CORE_TASK_TASK_TREE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "common/Execution/ExecutionContract.h"

namespace dcp::platform {

using TaskTimePoint = std::chrono::steady_clock::time_point;

struct TaskTreeLimits
{
    std::size_t maxDepth = 8;
    std::size_t maxTasks = 1024;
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
        std::string rootTaskId, execution_contract::ExecutionTarget rootRelease,
        std::vector<execution_contract::ExecutionTarget> dependencies, TaskTimePoint deadline,
        TaskTreeLimits limits = {}
    );
    /** @brief 只绑定已准入且未绑定的任务；节点、插件、scope 身份由可信装配层提供。 */
    bool BindScope(const execution_contract::TaskScope& scope);
    /** @brief 完整匹配当前 scope 后关闭调用权限；旧 scope 的迟到关闭不影响新绑定。 */
    bool CloseScope(const execution_contract::TaskScope& scope);
    /** @brief 验证当前父作用域、期限、深度及冻结发布，成功后原子计入子任务。 */
    std::variant<ChildTaskAdmission, TaskScopeFailure> AdmitChild(
        const execution_contract::TaskScope& caller, std::string taskId,
        const execution_contract::ExecutionTarget& requestedRelease, TaskTimePoint now
    );
    /** @brief 根取消、停止或根完成后的统一封口；不删除仍被借用的任务资源。 */
    void Close();
    std::size_t CreatedTasks() const noexcept;
    std::size_t OpenScopes() const noexcept;

private:
    struct Task
    {
        std::string parentTaskId;
        execution_contract::ExecutionTarget release;
        std::size_t depth = 0;
        std::optional<execution_contract::TaskScope> scope;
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
#endif  // DCP_PLATFORM_CORE_TASK_TASK_TREE_H
