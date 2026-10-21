#include "PluginTaskRpcBinding.h"

#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    TaskRpcBinding binding;
    binding.claimExecution = task::v13::PluginTaskService::descriptor()->FindMethodByName("ClaimExecution");
    binding.reportExecutionState =
        execution::v13::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v13::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v13::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    binding.queryTaskDelivery = task::v13::PluginTaskService::descriptor()->FindMethodByName("QueryTaskDelivery");
    binding.acquireActivity = task::v13::PluginTaskService::descriptor()->FindMethodByName("AcquireExecutionActivity");
    binding.queryActivity = task::v13::PluginTaskService::descriptor()->FindMethodByName("QueryExecutionActivity");
    binding.releaseActivity = task::v13::PluginTaskService::descriptor()->FindMethodByName("ReleaseExecutionActivity");
    return binding;
}
}  // namespace dcp::plugin
