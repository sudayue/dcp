/** @brief 插件执行协议转换与 RPC 请求、回复资源管理。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H

#include <functional>
#include <optional>

#include "plugin_runtime_v5.pb.h"

namespace dcp::plugin {
class PluginRuntime;
/** @brief 装配层提供通信只读事实，端口所有者覆盖监听和查询尾部。 */
struct PluginRuntimeObservation
{
    std::function<std::size_t()> outboundRpcTails;
    std::function<std::size_t()> dataServerTransfers;
    std::function<std::size_t()> dataClientTransfers;
};

class PluginRuntimeRpc final : public v5::PluginRuntimeService
{
public:
    /** @brief 借用统一入口到所有 RPC 尾部结束；不拥有运行机制。 */
    explicit PluginRuntimeRpc(PluginRuntime& runtime);
    void ConfigureObservation(PluginRuntimeObservation observation);
    void
    Probe(google::protobuf::RpcController*, const v5::ProbeRequest*, v5::ProbeResponse*, google::protobuf::Closure*)
        override;
    void
    Execute(google::protobuf::RpcController*, const execution::v5::ExecuteRequest*, execution::v5::ExecuteResponse*, google::protobuf::Closure*)
        override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v5::ExecutionControlRequest*, execution::v5::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v5::ExecutionControlRequest*, execution::v5::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime& m_runtime;
    std::optional<PluginRuntimeObservation> m_observation;
};
}  // namespace dcp::plugin
#endif
