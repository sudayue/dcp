#include "TaskControlRpcBinding.h"

#include "task_control_v8.pb.h"

namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    const auto* service = task::v8::TaskControlService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild"),
        service->FindMethodByName("InvokeChildStream")
    };
}
}  // namespace dcp
