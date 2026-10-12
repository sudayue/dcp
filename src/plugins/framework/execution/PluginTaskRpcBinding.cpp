#include "PluginTaskRpcBinding.h"

#include "task_v9.pb.h"

namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    const auto* service = task::v9::TaskInvocationService::descriptor();
    return {
        service->FindMethodByName("AuthorizeExecution"), service->FindMethodByName("ReportExecutionState"),
        service->FindMethodByName("CancelChild"), service->FindMethodByName("InvokeChildStream"),
        service->FindMethodByName("QueryTaskDelivery")
    };
}
}  // namespace dcp::plugin
