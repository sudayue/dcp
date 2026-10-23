#include "TaskControlRpcBinding.h"

#include "dcp/ProtocolNamespaces.h"
#include "task_control.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"
namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    TaskRpcBinding binding;
    binding.confirmTaskBinding = rpc::task::TaskControlService::descriptor()->FindMethodByName("ConfirmTaskBinding");
    binding.reportExecutionState =
        rpc::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = rpc::workflow::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = rpc::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}
}  // namespace dcp
