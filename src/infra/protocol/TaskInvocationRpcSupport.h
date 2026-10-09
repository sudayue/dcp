#ifndef DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H
#define DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H
#include <functional>
#include <optional>
#include <string>

#include "contracts/ChildInvocation.h"
#include "task_v4.pb.h"
namespace dcp::task_rpc {
void HandleChild(google::protobuf::RpcController*, const execution::v4::ExecuteRequest*, task::v4::InvokeChildResponse*, google::protobuf::Closure*, const std::string&, std::size_t, const std::function<std::optional<execution_contract::ExecutionOutcome>(const execution_contract::TaskScope&)>&, const execution_contract::ChildInvokePort&);
void AuthorizeTask(google::protobuf::RpcController*, const task::v4::AuthorizeExecutionRequest*, task::v4::AuthorizeExecutionResponse*, google::protobuf::Closure*, const std::string&, std::size_t, const std::function<std::optional<execution_contract::ExecutionOutcome>(execution_contract::ExecutionInvocation&, std::size_t)>&);
}  // namespace dcp::task_rpc
#endif
