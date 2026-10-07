/** @brief 子调用的拥有型结果及控制节点已固定的输出合同。 */
#ifndef DCP_COMMON_EXECUTION_CHILD_INVOCATION_H
#define DCP_COMMON_EXECUTION_CHILD_INVOCATION_H

#include <chrono>
#include <functional>
#include <string>

#include "ExecutionContract.h"

namespace dcp::execution_contract {

struct ChildOutcome
{
    ExecutionOutcome outcome;
    PluginDescriptor descriptor{};
    std::string pluginInstanceId{};
};

using ChildDone = std::function<void(ChildOutcome)>;
/** @brief 成功时缩短本跳剩余期限；本机插件端同时领取 scope 的一次执行权。 */
using TaskExecutionAuthorizer = std::function<std::optional<ExecutionOutcome>(ExecutionInvocation&)>;
using ChildInvokePort = std::function<void(ExecutionInvocation, std::chrono::steady_clock::time_point, ChildDone)>;

}  // namespace dcp::execution_contract
#endif  // DCP_COMMON_EXECUTION_CHILD_INVOCATION_H
