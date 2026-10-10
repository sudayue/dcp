#include "TaskControlRpcBinding.h"

#include "task_control_v7.pb.h"

namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    const auto* service = task::v7::TaskControlService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild")
    };
}
}  // namespace dcp
