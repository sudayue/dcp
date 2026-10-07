/** @brief 准确scope的短时状态与取消RPC；不发起或重放业务。 */
#ifndef DCP_COMMON_PROTOCOL_EXECUTION_CONTROL_CLIENT_H
#define DCP_COMMON_PROTOCOL_EXECUTION_CONTROL_CLIENT_H

#include <memory>
#include <optional>
#include <string>

#include "common/Execution/ExecutionState.h"

namespace dcp {
enum class ExecutionControlDestination
{
    kPlugin,
    kNode,
    kLocalTask,
    kControl,
};

/** @brief 同步短RPC在锁外使用；调用对象寿命覆盖返回，未知状态不会转换为退出。 */
class ExecutionControlClient final
{
public:
    ExecutionControlClient(std::string endpoint, ExecutionControlDestination destination, int timeoutMs = 200);
    ~ExecutionControlClient();
    std::optional<execution_contract::ExecutionState> Query(const execution_contract::TaskScope& scope) const;
    bool Cancel(const execution_contract::TaskScope& scope, execution_contract::ExecutionCode reason) const;
    bool Report(const execution_contract::ExecutionState& state) const;
    bool CancelChild(const execution_contract::TaskScope& caller, const std::string& requestId) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif  // DCP_COMMON_PROTOCOL_EXECUTION_CONTROL_CLIENT_H
