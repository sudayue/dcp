#include "PluginTaskRpcBinding.h"

#include "task_v4.pb.h"

namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    const auto* service = task::v4::TaskInvocationService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild"),
        [](const execution_contract::TaskScope& scope) { return scope.nodeInstanceId; }
    };
}
}  // namespace dcp::plugin
