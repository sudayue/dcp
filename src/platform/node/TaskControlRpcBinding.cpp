#include "TaskControlRpcBinding.h"

#include "task_control_v10.pb.h"
#include "task_lifecycle_v10.pb.h"
#include "workflow_v10.pb.h"
namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    TaskRpcBinding binding;
    binding.confirmTaskBinding = task::v10::TaskControlService::descriptor()->FindMethodByName("ConfirmTaskBinding");
    binding.reportExecutionState =
        execution::v10::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v10::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v10::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}
}  // namespace dcp
