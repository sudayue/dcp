
#include "ExecutionTransportFailure.h"

#include <utility>

#include <brpc/controller.h>

namespace dcp {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using execution_contract::ExecutionFailure;
using execution_contract::ExecutionOutcome;

ExecutionTransportFailure ClassifyExecutionTransportFailure(int errorCode, std::string detail, std::string_view peer)
{
    ExecutionTransportFailure failure;
    if (errorCode == static_cast<int>(brpc::ERPCTIMEDOUT)) {
        failure.outcome = {
            ExecutionFailure::Create(ExecutionCode::kTimeout, ExecutionFact::kMayContinue),
            std::string(peer) + " RPC 超时：" + detail,
        };
        return failure;
    }
    if (errorCode == brpc::EINTERNAL) {
        failure.outcome = {
            ExecutionFailure::Create(ExecutionCode::kInternal, ExecutionFact::kMayContinue),
            "RPC 服务内部错误",
        };
        return failure;
    }
    if (errorCode == brpc::EREQUEST) {
        failure.outcome = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "RPC 服务拒绝请求");
        return failure;
    }
    if (errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED) {
        failure.outcome = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, std::string(peer) + " RPC 容量已满");
        return failure;
    }
    failure.outcome = {
        ExecutionFailure::Create(ExecutionCode::kTransportFailure, ExecutionFact::kMayContinue),
        std::move(detail),
    };
    failure.retireChannel = true;
    return failure;
}
ExecutionTransportFailure ClassifyStreamHandshakeFailure(int errorCode, std::string detail, std::string_view peer)
{
    if (errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED) {
        // 正式流握手在 RPC 准入或接纳流容量检查处拒绝；正文与执行授权尚未交付。
        ExecutionTransportFailure failure;
        failure.outcome = ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, std::string(peer) + " RPC 容量已满");
        return failure;
    }
    if (errorCode == brpc::EREQUEST) {
        ExecutionTransportFailure failure;
        failure.outcome = {
            ExecutionFailure::Create(ExecutionCode::kTransportFailure, ExecutionFact::kMayContinue),
            std::string(peer) + " 流握手无法建立：" + detail,
        };
        failure.retireChannel = true;
        return failure;
    }
    return ClassifyExecutionTransportFailure(errorCode, std::move(detail), peer);
}
}  // namespace dcp
