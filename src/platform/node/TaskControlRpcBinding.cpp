#include "TaskControlRpcBinding.h"

#include "task_control_v11.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    TaskRpcBinding binding;
    binding.confirmTaskBinding = task::v11::TaskControlService::descriptor()->FindMethodByName("ConfirmTaskBinding");
    binding.reportExecutionState =
        execution::v11::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v11::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v11::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}
}  // namespace dcp
