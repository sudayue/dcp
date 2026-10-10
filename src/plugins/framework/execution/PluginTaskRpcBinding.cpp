#include "PluginTaskRpcBinding.h"

#include "task_v5.pb.h"

namespace dcp::plugin {
TaskRpcBinding BindPluginTaskRpc()
{
    const auto* service = task::v5::TaskInvocationService::descriptor();
    return {
        service->FindMethodByName("InvokeChild"), service->FindMethodByName("AuthorizeExecution"),
        service->FindMethodByName("ReportExecutionState"), service->FindMethodByName("CancelChild")
    };
}
}  // namespace dcp::plugin
