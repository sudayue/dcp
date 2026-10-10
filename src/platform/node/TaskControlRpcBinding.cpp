#include "TaskControlRpcBinding.h"

#include "task_control_v4.pb.h"

namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    const auto* service = task::v4::TaskControlService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild"),
        [](const execution_contract::TaskScope& scope) { return scope.controlInstanceId; }
    };
}
}  // namespace dcp
