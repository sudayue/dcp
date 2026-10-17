/** @brief 准确插件实例的任务接纳、取消和真实执行状态查询。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H

#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"

namespace brpc {
class Server;
}
namespace dcp::plugin {
class PluginRuntime;
class PluginTaskDelivery;

class PluginRuntimeRpc final : public execution::v12::ExecutionControlService, public task::v12::PluginExecutionService
{
public:
    /** @brief 借用统一入口及任务交付至所有 RPC 尾部结束；独立本地宿主可不装配任务交付。 */
    PluginRuntimeRpc(PluginRuntime& runtime, PluginTaskDelivery* delivery);
    /** @brief 按明确服务基类注册；没有 Platform 连接时只注册执行控制服务。 */
    bool RegisterServices(brpc::Server& server);
    void
    ExecuteTask(google::protobuf::RpcController*, const task::v12::TaskAssignment*, task::v12::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest*, execution::v12::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest*, execution::v12::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime& m_runtime;
    PluginTaskDelivery* m_delivery;
};
}  // namespace dcp::plugin
#endif
