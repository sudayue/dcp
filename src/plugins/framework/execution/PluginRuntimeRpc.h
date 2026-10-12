/** @brief 插件执行协议转换与 RPC 请求、回复资源管理。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_RUNTIME_RPC_H

#include <functional>
#include <optional>

#include "plugin_runtime_v8.pb.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
class PluginRuntime;
/** @brief 装配层提供通信只读事实，端口所有者覆盖监听和查询尾部。 */
struct PluginRuntimeObservation
{
    std::function<std::size_t()> outboundRpcTails;
};

class PluginRuntimeRpc final : public v8::PluginRuntimeService
{
public:
    /** @brief 借用统一入口到所有 RPC 尾部结束；不拥有运行机制。 */
    explicit PluginRuntimeRpc(PluginRuntime& runtime);
    PluginRuntimeRpc(PluginRuntime& runtime, TaskStreamOptions options);
    /** @brief 宿主与调用端共用同一流容量及本地缓存，停止和排空仍由整代协调。 */
    PluginRuntimeRpc(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams);
    /** @brief 停止新握手并关闭现有流；必须在等待 Runtime 排空之前发起。 */
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void
    ExecuteStream(google::protobuf::RpcController*, const task_stream::v8::TaskStreamOpenRequest*, task_stream::v8::TaskStreamOpenResponse*, google::protobuf::Closure*)
        override;
    void ConfigureObservation(PluginRuntimeObservation observation);
    void
    Probe(google::protobuf::RpcController*, const v8::ProbeRequest*, v8::ProbeResponse*, google::protobuf::Closure*)
        override;
    void
    Execute(google::protobuf::RpcController*, const execution::v8::ExecuteRequest*, execution::v8::ExecuteResponse*, google::protobuf::Closure*)
        override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest*, execution::v8::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest*, execution::v8::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime& m_runtime;
    std::shared_ptr<TaskStream> m_stream;
    TaskRelay m_rejectedStreams;
    std::optional<PluginRuntimeObservation> m_observation;
};
}  // namespace dcp::plugin
#endif
