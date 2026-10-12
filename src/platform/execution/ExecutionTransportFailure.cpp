
#include "ExecutionTransportFailure.h"

#include <utility>

#include <brpc/controller.h>

namespace dcp {
ExecutionTransportFailure ClassifyExecutionTransportFailure(int errorCode, std::string detail, std::string_view peer)
{
    using execution_contract::ExecutionCode;
    using execution_contract::ExecutionOutcome;
    if (errorCode == static_cast<int>(brpc::ERPCTIMEDOUT)) {
        return {
            ExecutionOutcome::Failed(
                ExecutionCode::kTimeout, std::string(peer) + " RPC 超时：" + detail, {}, std::nullopt, true
            ),
            false
        };
    }
    if (errorCode == brpc::EINTERNAL) {
        return {ExecutionOutcome::Failed(ExecutionCode::kInternal, "RPC 服务内部错误", {}, std::nullopt, true), false};
    }
    if (errorCode == brpc::EREQUEST) {
        return {ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "RPC 服务拒绝请求"), false};
    }
    if (errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED) {
        return {ExecutionOutcome::Failed(ExecutionCode::kUnavailable, std::string(peer) + " RPC 容量已满"), false};
    }
    return {
        ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, std::move(detail), {}, std::nullopt, true), true
    };
}
ExecutionTransportFailure ClassifyStreamHandshakeFailure(int errorCode, std::string detail, std::string_view peer)
{
    if (errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED) {
        // 正式流握手在 RPC 准入或接纳流容量检查处拒绝；正文与执行授权尚未交付。
        return {
            execution_contract::ExecutionOutcome::Rejected(
                execution_contract::ExecutionCode::kUnavailable, std::string(peer) + " RPC 容量已满"
            ),
            false
        };
    }
    if (errorCode == brpc::EREQUEST) {
        return {
            execution_contract::ExecutionOutcome::Failed(
                execution_contract::ExecutionCode::kTransportFailure, std::string(peer) + " 流握手无法建立：" + detail,
                {}, std::nullopt, true
            ),
            true
        };
    }
    return ClassifyExecutionTransportFailure(errorCode, std::move(detail), peer);
}
}  // namespace dcp
