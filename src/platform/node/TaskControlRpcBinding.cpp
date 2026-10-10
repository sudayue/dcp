#include "TaskControlRpcBinding.h"

#include "task_control_v5.pb.h"

namespace dcp {
TaskRpcBinding BindTaskControlRpc()
{
    const auto* service = task::v5::TaskControlService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild")
    };
}
}  // namespace dcp
