/** @brief 本机子调用及节点代理共用的拥有型 v10 客户端，关闭与字节数无关。 */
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
     * @param timeout 子调用和通道最长等待，单位毫秒。
     */
    TaskInvocationClient(
        std::string endpoint, TaskRpcBinding binding, std::string callerInstanceId, int timeout = 120000
    );
    ~TaskInvocationClient();
    TaskInvocationClient(const TaskInvocationClient&) = delete;
    TaskInvocationClient& operator=(const TaskInvocationClient&) = delete;
    /** @brief 代理子调用建立下游流并返回完整绑定或失败；调用方安装合同后才开放正文。 */
    std::variant<TaskStreamContract, TaskReport> OpenChildStream(
        execution_contract::ChildCallMetadata metadata, const std::string& expectedInstanceId,
        TaskRelay::Session& relay, TaskStreamChildRequest child
    );
    /** @brief 父插件拥有输入及完整本地结果；取消及尾部纳入本客户端账本，不重执行。 */
    std::function<void()> InvokeTaskAsync(
        execution_contract::ChildCallMetadata metadata, payload::Payload input,
        std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
        TaskDone done, const std::string& expectedInstanceId
    );
    /** @brief 确认控制/本机已有绑定；只发送输入长度及合同，不复制载荷。
     * 公共一次授权响应丢失时只查询原任务；确认原授权仍有效后继续，绝不再次授权。
     * 同步 RPC 使用拥有状态并计入 Close/WaitDrained，调用方须在自身锁外调用。
     */
    std::optional<execution_contract::ExecutionOutcome> ConfirmTaskBinding(
        execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId
    );
    std::optional<execution_contract::ExecutionOutcome> ClaimExecution(
        execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId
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
    std::optional<execution_contract::ExecutionOutcome> Confirm(
        execution_contract::ExecutionAuthorization&, const std::string&, bool claimExecution
    );
    struct State;
    std::shared_ptr<State> m_state;
};
}  // namespace dcp
#endif  // DCP_TRANSPORT_TASK_INVOCATION_CLIENT_H
