/** @brief 本机子调用及节点代理共用的拥有型 v4 客户端，关闭与字节数无关。 */
#ifndef DCP_COMMON_PROTOCOL_SUBTASK_CLIENT_H
#define DCP_COMMON_PROTOCOL_SUBTASK_CLIENT_H

#include <chrono>
#include <functional>
#include <memory>
#include <string>

#include "common/Execution/ChildInvocation.h"

namespace dcp {
enum class TaskRpcDestination
{
    kLocalNode,
    kControl,
};

class SubtaskClient final
{
public:
    SubtaskClient(std::string endpoint, TaskRpcDestination destination, int timeoutMs = 120000);
    ~SubtaskClient();
    SubtaskClient(const SubtaskClient&) = delete;
    SubtaskClient& operator=(const SubtaskClient&) = delete;
    /** @brief 拥有请求、Controller、响应、Channel 和完成尾部；不重试或备用发起。
     * 返回的取消函数请求本跳 RPC 收敛，不能宣称远端执行已退出。
     */
    std::function<void()> InvokeAsync(
        execution_contract::ExecutionInvocation invocation, std::chrono::steady_clock::time_point deadline,
        execution_contract::ChildDone done
    );
    /** @brief 确认控制/本机已有绑定；只发送输入长度及合同，不复制载荷。
     * 同步 RPC 使用拥有状态并计入 Close/WaitDrained，调用方须在自身锁外调用。
     */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionInvocation& invocation
    );
    /** @brief 停止准入并取消在途本跳；不等待自身完成回调。 */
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
#endif  // DCP_COMMON_PROTOCOL_SUBTASK_CLIENT_H
