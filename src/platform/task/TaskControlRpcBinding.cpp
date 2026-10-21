#include "TaskControlRpcBinding.h"

#include "task_control_v13.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    TaskRpcBinding binding;
    binding.confirmTaskBinding = task::v13::TaskControlService::descriptor()->FindMethodByName("ConfirmTaskBinding");
    binding.reportExecutionState =
        execution::v13::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v13::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v13::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}
}  // namespace dcp
