#include "PluginTaskRpcBinding.h"

#include "task_execution_v10.pb.h"
#include "task_lifecycle_v10.pb.h"
#include "workflow_v10.pb.h"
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
