/** @brief 子调用与执行确认的共同值端口，不管理协议或运行生命周期。 */
#ifndef DCP_CONTRACTS_CHILD_INVOCATION_H
#define DCP_CONTRACTS_CHILD_INVOCATION_H

#include <chrono>
#include <functional>
#include <string>

#include "ExecutionContract.h"

namespace dcp::execution_contract {

/** @brief 成功时缩短本跳剩余期限；本机插件端同时领取 scope 的一次执行权。 */
using TaskExecutionAuthorizer = std::function<std::optional<ExecutionOutcome>(ExecutionAuthorization&)>;
using ChildInvokePort = std::function<void(ChildInvocation, std::chrono::steady_clock::time_point, ExecutionDone)>;

}  // namespace dcp::execution_contract
#endif  // DCP_CONTRACTS_CHILD_INVOCATION_H
