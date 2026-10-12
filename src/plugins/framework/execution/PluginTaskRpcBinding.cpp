#include "PluginTaskRpcBinding.h"

#include "task_v8.pb.h"

namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    const auto* service = task::v8::TaskInvocationService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild"),
        service->FindMethodByName("InvokeChildStream")
    };
}
}  // namespace dcp::plugin
