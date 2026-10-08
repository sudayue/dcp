/** @brief 控制节点的根任务树、冻结依赖和子调用准入；不建立第二份 Job 状态。 */
#ifndef DCP_PLATFORM_RUNTIME_TASK_TASK_COORDINATOR_H
#define DCP_PLATFORM_RUNTIME_TASK_TASK_COORDINATOR_H

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "TaskExecutionPort.h"
#include "common/Execution/ChildInvocation.h"
#include "common/Execution/ExecutionState.h"
#include "core/task/TaskTypes.h"

namespace dcp {
class WorkerService;
namespace data {
class ProducerDataStore;
}

/** @brief 控制配置声明的精确发布依赖；按根发布匹配，接纳时复制冻结。 */
struct TaskDependencyPolicy
{
    execution_contract::ExecutionTarget root;
    std::vector<execution_contract::ExecutionTarget> dependencies;
};

/** @brief 所有根共享的记录与计算信用上限；记录包含根和已终态但尚未排空的任务。 */
struct TaskCoordinatorOptions
{
    std::size_t maxRootTrees = 10000;
    std::size_t maxTaskRecords = 65536;
    std::size_t maxComputeInvocations = 4;
};

class TaskCoordinator final
{
public:
    /** @brief 借用可选输入发布存储至真实排空；正式装配传入本节点存储，独立值消费者可省略。 */
    TaskCoordinator(
        std::string controlInstanceId, WorkerService& nodes, TaskExecutionPort execution,
        std::vector<TaskDependencyPolicy> dependencies = {}, TaskCoordinatorOptions options = {},
        data::ProducerDataStore* dataStore = nullptr
    );
    ~TaskCoordinator();
    /** @brief 根 Job 接纳时冻结发布、操作和期限；失败不保留树。 */
    std::optional<execution_contract::ExecutionOutcome> AdmitRoot(
        const std::string& jobId, execution_contract::ExecutionInvocation& invocation, TaskTimePoint deadline
    );
    /** @brief 由 Job 的唯一终态通知封口；不表示实际执行和 RPC 已退出。 */
    void FinishRoot(const std::string& jobId);
    /** @brief 精确匹配已绑定代次后记录真实退出；关闭scope仍允许报告，未知或旧代次返回false。 */
    bool ReportExecutionExited(const execution_contract::TaskScope& scope);
    using ExecutionCancelPort = std::function<
        bool(const WorkerDispatchTarget&, const execution_contract::TaskScope&, execution_contract::ExecutionCode)>;
    void ConfigureLifecycle(ExecutionCancelPort cancel);
    bool ReportExecutionState(const execution_contract::ExecutionState& state);
    bool CancelRoot(const std::string& jobId, execution_contract::ExecutionCode reason);
    bool CancelChild(const execution_contract::TaskScope& caller, const std::string& requestId);
    TaskCoordinatorSnapshot Snapshot() const;
    /** @brief 只读取准确绑定根执行的最新有界进度；叶任务不能覆盖根进度，缺失为正常尚未报告。 */
    std::optional<execution_contract::ExecutionProgress> RootProgress(const std::string& jobId) const;
    /** @brief Close后等待全部根记录、准确执行与传输借用排空；未知退出不会满足等待条件。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    /** @brief 执行节点只确认控制已绑定的精确 scope/合同/关联和预算，不复制业务输入。 */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
    ) const;
    /** @brief 具体实例选择后绑定根 scope，再调用与子任务相同的执行端口。 */
    void ExecuteRoot(
        WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation, TaskTimePoint deadline,
        execution_contract::ExecutionDone done
    );
    /** @brief 两次核对父授权及当前节点代次，子调用绕过 HTTP 根队列，完成可内联。 */
    void InvokeChild(
        execution_contract::ExecutionInvocation invocation, TaskTimePoint deadline, execution_contract::ChildDone done
    );
    void Close();

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_RUNTIME_TASK_TASK_COORDINATOR_H
