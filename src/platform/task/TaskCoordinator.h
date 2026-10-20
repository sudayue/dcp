/** @brief 控制节点的根任务树、冻结发布和子调用准入；不维护根请求的业务终态。 */
#ifndef DCP_PLATFORM_TASK_TASK_COORDINATOR_H
#define DCP_PLATFORM_TASK_TASK_COORDINATOR_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "TaskCoordinatorOptions.h"
#include "TaskExecutionPort.h"
#include "TaskTypes.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "node/NodeTypes.h"

namespace dcp {
struct TaskStreamChildRequest;
struct TaskStreamContract;
class NodeService;

class TaskCoordinator final
{
    struct Call;

public:
    /** @brief 已绑定的子任务转发记录，拥有目录预留及真实通信尾部，不拥有正文。 */
    class Task final
    {
    public:
        ~Task();
        Task(const Task&) = delete;
        Task& operator=(const Task&) = delete;
        const NodeDispatchTarget& Target() const noexcept;
        const execution_contract::ExecutionAssignment& Metadata() const noexcept;
        TaskTimePoint Deadline() const noexcept;
        /** @brief 从所选实例固定能力及建流长度缓存建立正文合同，不继承父结果预算。 */
        TaskStreamContract Contract() const;
        /** @brief 领取一次转发权；已完成或重复领取返回 false。 */
        bool Begin();
        /** @brief 合法回执元数据证明业务返回，完整交付及真实排空仍由各自事实确认。 */
        void ObserveReturned();
        void Complete(TaskReport report);

    private:
        friend class TaskCoordinator;
        explicit Task(std::shared_ptr<Call> call);
        std::shared_ptr<Call> m_call;
    };
    /** @brief 正文前核对父来源、选择并绑定子任务；失败不保留新任务或预留。
     * 计算槽暂满时在父期限内等待容量通知；会话和记录硬上限不足仍明确拒绝。
     * 等待只占有界准备记录，不绑定任务、不接收正文或重试执行。
     * 准备失败直接返回；绑定后的取消由记录自身承接，Begin 会拒绝已完成的记录。
     */
    std::variant<std::shared_ptr<Task>, TaskReport> PrepareChildTask(dcp::TaskStreamChildRequest metadata);
    /** @brief 借用节点目录及执行端口至实际排空；不保管或发布任务正文。 */
    TaskCoordinator(
        std::string controlInstanceId, NodeService& nodes, TaskExecutionPort execution,
        TaskCoordinatorOptions options = {}
    );
    ~TaskCoordinator();
    /** @brief 结果空间预留后，复核可变目录事实并接纳准备时的冻结任务树。 */
    std::optional<execution_contract::ExecutionOutcome> AdmitRoot(
        const std::string& rootTaskId, const RootTaskAdmission& admission
    );
    /** @brief 由根请求的唯一终态通知封口；不表示实际执行和 RPC 已退出。 */
    void FinishRoot(const std::string& rootTaskId);
    using ExecutionCancelPort =
        std::function<bool(const NodeDispatchTarget&, const std::string&, execution_contract::ExecutionCode)>;
    void ConfigureLifecycle(ExecutionCancelPort cancel);
    /** @brief 维护已由线上解码或本机账本接纳的状态，确认准确节点的终态报告。
     * 已回收任务保留至多 maxTaskRecords 条轻量准确绑定，允许迟到或重复 Drained 报告获得确认；
     * 容量满时淘汰最旧确认，淘汰后按未知任务拒绝，不承诺无限历史重试。
     * 未知任务、空历史来源、非 Drained 历史报告和不匹配节点拒绝；不恢复树、信用或业务结果。
     */
    bool ReportExecutionState(
        const execution_contract::ExecutionState& state, const std::string& reporterInstanceId = {}
    );
    bool CancelRoot(const std::string& rootTaskId, execution_contract::ExecutionCode reason);
    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& requesterInstanceId = {},
        const std::string& callerPluginInstanceId = {}
    );
    TaskCoordinatorSnapshot Snapshot() const;
    /** @brief 只读取准确绑定根执行的最新有界进度；叶任务不能覆盖根进度，缺失为正常尚未报告。 */
    std::optional<execution_contract::ExecutionProgress> RootProgress(const std::string& rootTaskId) const;
    /** @brief Close后等待全部根记录、准确执行与传输借用排空；未知退出不会满足等待条件。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    /** @brief 按整代绝对期限等待；期限已过仍复核当前排空事实。 */
    bool WaitDrainedUntil(TaskTimePoint deadline);
    /** @brief 执行节点只确认控制已绑定的精确 taskId/合同/关联，不复制业务输入。 */
    std::optional<execution_contract::ExecutionOutcome> ConfirmTaskBinding(
        const execution_contract::ExecutionAssignment& metadata, TaskTimePoint& deadline
    ) const;
    /** @brief 根执行的一次派发回调；完成可内联，捕获必须覆盖真实执行与传输尾部。 */
    struct RootExecutionCallbacks
    {
        TaskPayloadReceiverFactory receiveResult;
        TaskDone done;
        /// 仅在预留成功后、实际执行前调用；返回 false 阻止执行。
        std::function<bool()> onDispatch;
    };
    /** @brief 尝试原子预留根执行容量。false 表示暂满，输入和完成权仍归队列。
     * true 表示已派发或终结；完成对象继续覆盖实际执行和传输借用的整个使用期。
     */
    bool TryExecuteRoot(const std::string& rootTaskId, payload::Payload& input, RootExecutionCallbacks callbacks);
    /** @brief 可用目录或计算槽变化后唤醒尚未绑定的子调用准备。 */
    void NotifyCapacityChanged();
    void Close();

private:
    struct Impl;
    std::optional<execution_contract::ExecutionOutcome> PrepareChildTaskRecord(
        const std::shared_ptr<Task>& task, dcp::TaskStreamChildRequest metadata
    );
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_TASK_TASK_COORDINATOR_H
