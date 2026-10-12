/** @brief 插件运维探针、准确实例取消和真实执行状态查询。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H

#include <functional>
#include <optional>

#include "PluginTaskSubscription.h"
#include "plugin_runtime_v9.pb.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
class PluginRuntime;
/** @brief 装配层提供通信只读事实，端口所有者覆盖监听和查询尾部。 */
struct PluginRuntimeObservation
{
    std::function<std::size_t()> outboundRpcTails;
    std::function<PluginTaskSubscriptionSnapshot()> subscription;
};

class PluginRuntimeRpc final : public v9::PluginRuntimeService
{
public:
    /** @brief 借用统一入口到所有 RPC 尾部结束；不拥有运行机制。 */
    explicit PluginRuntimeRpc(PluginRuntime& runtime);
    /** @brief 只读观测共用流池；停止和排空由宿主整代所有者协调。 */
    PluginRuntimeRpc(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams);
    void ConfigureObservation(PluginRuntimeObservation observation);
    void
    Probe(google::protobuf::RpcController*, const v9::ProbeRequest*, v9::ProbeResponse*, google::protobuf::Closure*)
        override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest*, execution::v9::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest*, execution::v9::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime& m_runtime;
    std::shared_ptr<TaskStream> m_stream;
    std::optional<PluginRuntimeObservation> m_observation;
};
}  // namespace dcp::plugin
#endif
