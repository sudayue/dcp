#include "PluginTaskRpcBinding.h"

#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    TaskRpcBinding binding;
    binding.claimExecution = dcp::task::PluginTaskService::descriptor()->FindMethodByName("ClaimExecution");
    binding.reportExecutionState =
        dcp::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    binding.queryTaskDelivery = dcp::task::PluginTaskService::descriptor()->FindMethodByName("QueryTaskDelivery");
    return binding;
}
}  // namespace dcp::plugin
