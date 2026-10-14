#include "PluginTaskRpcBinding.h"

#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    TaskRpcBinding binding;
    binding.claimExecution = task::v10::PluginTaskService::descriptor()->FindMethodByName("ClaimExecution");
    binding.reportExecutionState =
        execution::v10::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v10::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v10::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    binding.queryTaskDelivery = task::v10::PluginTaskService::descriptor()->FindMethodByName("QueryTaskDelivery");
    return binding;
}
}  // namespace dcp::plugin
