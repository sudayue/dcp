#include "TaskControlRpcBinding.h"

#include "task_control.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    TaskRpcBinding binding;
    binding.confirmTaskBinding = dcp::task::TaskControlService::descriptor()->FindMethodByName("ConfirmTaskBinding");
    binding.reportExecutionState =
        dcp::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}
}  // namespace dcp
