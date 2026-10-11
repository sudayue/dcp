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
namespace data {
class ProducerDataStore;
}

class TaskCoordinator final
{
public:
    /** @brief 借用可选输入发布存储至真实排空；正式装配传入本节点存储，独立值消费者可省略。 */
    TaskCoordinator(
        std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution,
        std::vector<TaskDependencyPolicy> dependencies = {}, TaskCoordinatorOptions options = {},
        data::ProducerDataStore* dataStore = nullptr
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
    /** @brief 两次核对父授权及当前节点代次，子调用绕过 HTTP 根队列，完成可内联。 */
    void InvokeChild(
        execution_contract::ChildInvocation invocation, TaskTimePoint deadline, execution_contract::ExecutionDone done
    );
    void Close();

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_JOB_TASK_COORDINATOR_H
