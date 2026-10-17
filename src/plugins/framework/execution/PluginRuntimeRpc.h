/** @brief 准确插件实例的任务取消和真实执行状态查询。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#include "task_lifecycle.pb.h"
namespace dcp::plugin {
class PluginRuntime;
class PluginRuntimeRpc final : public execution::v12::ExecutionControlService
{
public:
    /** @brief 借用统一入口至所有 RPC 尾部结束，不拥有运行机制。 */
    explicit PluginRuntimeRpc(PluginRuntime& runtime);
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest*, execution::v12::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest*, execution::v12::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime& m_runtime;
};
}  // namespace dcp::plugin
#endif
