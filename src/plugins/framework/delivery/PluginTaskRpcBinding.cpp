#include "PluginTaskRpcBinding.h"

#include "dcp/ProtocolNamespaces.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    TaskRpcBinding binding;
    binding.claimExecution = rpc::task::PluginTaskService::descriptor()->FindMethodByName("ClaimExecution");
    binding.reportExecutionState =
        rpc::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = rpc::workflow::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = rpc::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    binding.queryTaskDelivery = rpc::task::PluginTaskService::descriptor()->FindMethodByName("QueryTaskDelivery");
    return binding;
}
}  // namespace dcp::plugin
