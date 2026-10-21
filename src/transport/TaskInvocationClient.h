/** @brief 本机子调用及节点代理共用的拥有型 v13 客户端，关闭与字节数无关。 */
#ifndef DCP_TRANSPORT_TASK_INVOCATION_CLIENT_H
#define DCP_TRANSPORT_TASK_INVOCATION_CLIENT_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "TaskRpcBinding.h"
#include "TaskStream.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"

namespace dcp {
class TaskInvocationClient final
{
public:
    /** @brief 拥有角色绑定；非法方法/消息合同或空实例规则在构造时拒绝。
     * @param timeout RPC 握手及控制请求最长等待，单位毫秒；不改变任务绝对期限。
     */
    TaskInvocationClient(
        std::string endpoint, TaskRpcBinding binding, std::string callerInstanceId, int timeout = 120000
    );
    ~TaskInvocationClient();
    TaskInvocationClient(const TaskInvocationClient&) = delete;
    TaskInvocationClient& operator=(const TaskInvocationClient&) = delete;
    /** @brief 代理子调用建立下游流并返回完整绑定或失败；调用方安装合同后才开放正文。 */
    std::variant<TaskStreamContract, TaskReport> OpenChildStream(
        TaskStreamChildRequest child, TaskRelay::Session& relay
    );
    /** @brief 父插件拥有输入及完整本地结果；取消及尾部纳入本客户端账本，不重执行。 */
    std::function<void()> InvokeTaskAsync(
        TaskStreamChildRequest child, payload::Payload input, TaskStream& streams,
        TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    /** @brief 确认控制/本机已有绑定；只发送冻结元数据，不复制载荷或重复输入长度。
     * 本方法不重试或查询恢复；RPC 失败直接返回失败，由上层保留原任务并决定后续查询。
     * 同步 RPC 使用拥有状态并计入 Close/WaitDrained，调用方须在自身锁外调用。
     * @return 空值表示确认成功，deadline 已按本跳发起时刻和远端剩余值收紧；非空只含失败。
     * 失败不重置期限，也不能作为真实退出或允许重放的证明。
     */
    std::optional<execution_contract::ExecutionOutcome> ConfirmTaskBinding(
        const execution_contract::ExecutionAssignment& invocation, std::chrono::steady_clock::time_point& deadline
    );
    /** @brief 为已完整准备的同一任务领取一次执行权；空值成功，非空只含失败。
     * 成功只收紧 deadline；响应丢失时至多查询原任务，只有原 AUTHORIZED 且原期限未到才继续。
     * 恢复查询不重新领取执行权、不刷新期限；同步通信纳入关闭排空，不能在本服务锁内调用。
     */
    std::optional<execution_contract::ExecutionOutcome> ClaimExecution(
        const execution_contract::ExecutionReference& reference, std::chrono::steady_clock::time_point& deadline
    );
    /** @brief 申请同一任务/序号的活动许可；响应丢失时只查询该许可，不执行或重放业务。 */
    execution_contract::ExecutionActivityResult AcquireActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 查询原许可；关闭新调用后仍允许用于收尾核对。 */
    execution_contract::ExecutionActivityResult QueryActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 幂等释放准确许可；允许先于迟到的申请到达，关闭新调用后继续可用。 */
    execution_contract::ExecutionActivityResult ReleaseActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 报告准确执行事实；短 RPC 和通信尾部计入排空，不重试或重放执行。 */
    bool Report(const execution_contract::ExecutionState& state, const std::string& expectedInstanceId) const;
    /** @brief 请求取消准确父作用域的子调用；成功不证明子执行已退出。 */
    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
        const std::string& callerPluginInstanceId = {}
    ) const;
    /** @brief 停止子调用/执行确认并取消其在途 RPC，保留报告和子取消通道供退出收敛。 */
    void CloseInvocations();
    /** @brief 关闭全部通信准入并取消在途本跳；须在最终退出报告结束后使用。 */
    void Close();
    /** @brief 包含零字节请求及内联完成后的发起尾部；不得在自身回调内调用。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    /** @brief 当前实际RPC及发起/完成尾部计数，包含零字节调用；不能替代排空等待。 */
    std::size_t ActiveCalls() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};
}  // namespace dcp
#endif  // DCP_TRANSPORT_TASK_INVOCATION_CLIENT_H
