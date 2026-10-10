#include "PluginTaskRpcBinding.h"

#include "task_v7.pb.h"

namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    const auto* service = task::v7::TaskInvocationService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild")
    };
}
}  // namespace dcp::plugin
