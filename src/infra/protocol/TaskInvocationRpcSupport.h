#ifndef DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H
#define DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H

#include <functional>
#include <optional>
#include <string>

#include "contracts/ChildInvocation.h"
#include "task_v4.pb.h"

namespace dcp::task_rpc {
/** @brief 校验并派发子调用；回复状态覆盖 controller/response/done 的整个完成尾部。 */
void HandleChild(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done, const std::string& instanceId,
    std::size_t maxInputBytes,
    const std::function<std::optional<execution_contract::ExecutionOutcome>(const execution_contract::TaskScope&)>&
        validate,
    const execution_contract::ChildInvokePort& invoke
);

/** @brief 同步复核执行授权元数据，保留校验端口缩短的期限；返回时交付 done。 */
void AuthorizeTask(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done, const std::string& instanceId,
    std::size_t maxInputBytes,
    const std::function<
        std::optional<execution_contract::ExecutionOutcome>(execution_contract::ExecutionInvocation&, std::size_t)>&
        validate
);
}  // namespace dcp::task_rpc

#endif
