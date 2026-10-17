#include "PluginTaskRpcBinding.h"

#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    TaskRpcBinding binding;
    binding.claimExecution = task::v11::PluginTaskService::descriptor()->FindMethodByName("ClaimExecution");
    binding.reportExecutionState =
        execution::v11::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v11::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v11::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    binding.queryTaskDelivery = task::v11::PluginTaskService::descriptor()->FindMethodByName("QueryTaskDelivery");
    return binding;
}
}  // namespace dcp::plugin
