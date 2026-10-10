#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_TRANSPORT_FAILURE_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_TRANSPORT_FAILURE_H

#include <string>
#include <string_view>

#include "contracts/ExecutionContract.h"

namespace dcp {
struct ExecutionTransportFailure
{
    execution_contract::ExecutionOutcome outcome;
    bool retireChannel = false;
};
/** @brief 节点/插件两跳共享的RPC错误政策；保留超时执行不确定性与容量拒绝。
 * retireChannel只表示淘汰本次借用通道，调用方仍须按准确实例与通道身份复核。
 */
ExecutionTransportFailure ClassifyExecutionTransportFailure(int errorCode, std::string detail, std::string_view peer);
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_EXECUTION_TRANSPORT_FAILURE_H
