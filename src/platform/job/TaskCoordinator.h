/** @brief 控制节点的根任务树、冻结依赖和子调用准入；不建立第二份 Job 状态。 */
#ifndef DCP_PLATFORM_JOB_TASK_COORDINATOR_H
#define DCP_PLATFORM_JOB_TASK_COORDINATOR_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "TaskCoordinatorOptions.h"
#include "TaskExecutionPort.h"
#include "TaskTypes.h"
#include "contracts/ExecutionContract.h"
#include "node/NodeTypes.h"

namespace dcp {
class NodeService;

class TaskCoordinator final
{
public:
    /** @brief 已绑定的子任务转发记录，拥有目录预留及真实通信尾部，不拥有正文。 */
    class Task final
    {
    public:
        ~Task();
        Task(const Task&) = delete;
        Task& operator=(const Task&) = delete;
        const NodeDispatchTarget& Target() const noexcept;
        const execution_contract::ExecutionAuthorization& Metadata() const noexcept;
        TaskTimePoint Deadline() const noexcept;
        /** @brief 领取一次转发权；已完成或重复领取返回 false。 */
        bool Begin();
        /** @brief 合法回执元数据证明业务返回，完整交付及真实排空仍由各自事实确认。 */
        void ObserveReturned();
        void Complete(TaskReport report);

    private:
        friend class TaskCoordinator;
        struct Impl;
        explicit Task(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_impl;
    };
    /** @brief 正文前核对父来源、选择并绑定子任务；失败不保留新任务或预留。
     * 已交付子结果的执行/通信尾部尚占信用时，元数据准备受原期限与父取消约束等待归还。
     * 等待不接纳任务、不接收正文或重试执行；普通运行中容量不足仍直接拒绝。
     */
    std::variant<std::shared_ptr<Task>, TaskReport> PrepareChildTask(
        execution_contract::ChildCallMetadata metadata, TaskTimePoint deadline
    );
    /** @brief 借用节点目录及执行端口至实际排空；不保管或发布任务正文。 */
    TaskCoordinator(
        std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution,
        std::vector<TaskDependencyPolicy> dependencies = {}, TaskCoordinatorOptions options = {}
    );
    ~TaskCoordinator();
    /** @brief 查询根合同及单个实际实例预算，不预留节点或任务树。 */
    NodeAdmission InspectRoot(const execution_contract::ExecutionCall& invocation) const;
    /** @brief 根 Job 接纳时冻结发布、操作和期限；复核结果空间已预留的输出合同。 */
    std::optional<execution_contract::ExecutionOutcome> AdmitRoot(
        const std::string& jobId, execution_contract::ExecutionCall& invocation, TaskTimePoint deadline,
        std::optional<PayloadSchema> expectedOutput = std::nullopt
    );
    /** @brief 由 Job 的唯一终态通知封口；不表示实际执行和 RPC 已退出。 */
    void FinishRoot(const std::string& jobId);
    /** @brief 精确匹配已绑定代次后记录真实退出；关闭scope仍允许报告，未知或旧代次返回false。 */
    bool ReportExecutionExited(const std::string& taskId);
    using ExecutionCancelPort =
        std::function<bool(const NodeDispatchTarget&, const std::string&, execution_contract::ExecutionCode)>;
    void ConfigureLifecycle(ExecutionCancelPort cancel);
    bool ReportExecutionState(
        const execution_contract::ExecutionState& state, const std::string& reporterInstanceId = {}
    );
    bool CancelRoot(const std::string& jobId, execution_contract::ExecutionCode reason);
    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& requesterInstanceId = {},
        const std::string& callerPluginInstanceId = {}
    );
    TaskCoordinatorSnapshot Snapshot() const;
    /** @brief 只读取准确绑定根执行的最新有界进度；叶任务不能覆盖根进度，缺失为正常尚未报告。 */
    std::optional<execution_contract::ExecutionProgress> RootProgress(const std::string& jobId) const;
    /** @brief Close后等待全部根记录、准确执行与传输借用排空；未知退出不会满足等待条件。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    /** @brief 按整代绝对期限等待；期限已过仍复核当前排空事实。 */
    bool WaitDrainedUntil(TaskTimePoint deadline);
    /** @brief 执行节点只确认控制已绑定的精确 taskId/合同/关联和预算，不复制业务输入。 */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionAuthorization& metadata
    ) const;
    /** @brief 具体实例选择后绑定根 taskId，再调用与子任务相同的执行端口。 */
    void ExecuteRoot(
        const std::string& jobId, execution_contract::ExecutionCall invocation, TaskTimePoint deadline,
        execution_contract::ExecutionDone done
    );
    /** @brief 根结果交付到调用方已有预留；任务树和派发责任复用原根入口。 */
    void ExecuteRootTask(
        const std::string& jobId, execution_contract::ExecutionCall invocation, TaskTimePoint deadline,
        TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    bool HasTaskDelivery() const noexcept;
    /** @brief 两次核对父授权及当前节点代次，子调用绕过 HTTP 根队列，完成可内联。 */
    void InvokeChild(
        execution_contract::ChildInvocation invocation, TaskTimePoint deadline, execution_contract::ExecutionDone done
    );
    void Close();

private:
    using Completion = std::variant<execution_contract::ExecutionDone, TaskDone, TaskReportDone>;
    void ExecuteRootInput(
        const std::string& jobId, execution_contract::ExecutionCall invocation, TaskTimePoint deadline, Completion done,
        TaskPayloadReceiverFactory receiveResult
    );
    struct Impl;
    void PrepareChildTaskRecord(
        const std::shared_ptr<Task>& task, execution_contract::ChildCallMetadata metadata, TaskTimePoint deadline
    );
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_JOB_TASK_COORDINATOR_H
