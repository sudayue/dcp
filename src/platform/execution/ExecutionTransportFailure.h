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
/** @brief 流握手的原始 RPC 失败不能代替业务拒绝；EREQUEST 也可能来自尚未绑定即关闭的本地流。
 * 有效业务拒绝通过握手响应的 error 分支交付，保留其具体码及执行事实。
 * 正式握手的 ELIMIT/EOVERCROWDED 证明准入或流接纳容量拒绝，尚未交付正文及执行授权。
 */
ExecutionTransportFailure ClassifyStreamHandshakeFailure(int errorCode, std::string detail, std::string_view peer);
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_EXECUTION_TRANSPORT_FAILURE_H
