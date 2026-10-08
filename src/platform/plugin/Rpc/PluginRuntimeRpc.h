/** @file PluginRuntimeRpc.h
 * @brief v4 插件执行与 Probe 的协议适配。
 */
#ifndef DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H

#include <functional>
#include <memory>
#include <string>

#include "common/Data/rpc/DataClient.h"
#include "common/Execution/ChildInvocation.h"
#include "common/Plugin/PluginDescriptor.h"
#include "plugin_runtime_v4.pb.h"

namespace dcp::plugin {

class PluginRuntime;
class WorkflowRuntime;
class ExecutionTracker;
class RuntimeAdmission;
class RuntimeActivity;

/** @brief 宿主只读观测端口，各自账本采样不代表整体排空；借用的RPC服务须覆盖监听及查询尾部。 */
struct PluginRuntimeObservation
{
    std::shared_ptr<RuntimeActivity> activity;
    std::function<std::size_t()> outboundRpcTails;
    std::function<std::size_t()> dataServerTransfers;
};

/** @brief 固定描述与实例只在装配时提供；业务解析由同步执行器负责。 */
class PluginRuntimeRpc final : public v4::PluginRuntimeService
{
public:
    /** @brief 借用 Runtime；描述必须与实际容量一致，Runtime 寿命须覆盖所有 RPC。 */
    PluginRuntimeRpc(
        PluginRuntime& runtime, PluginDescriptor descriptor, std::string instanceName,
        std::optional<PluginInstancePolicy> policy = std::nullopt
    );
    /** @brief 混合宿主共用实例身份和准入；两个 Runtime 的寿命均覆盖 RPC 尾部。 */
    PluginRuntimeRpc(
        PluginRuntime* compute, WorkflowRuntime* workflow, PluginDescriptor descriptor, std::string instanceId,
        std::string instanceName, PluginInstancePolicy policy,
        execution_contract::TaskExecutionAuthorizer authorize = {}, std::shared_ptr<ExecutionTracker> executions = {},
        std::shared_ptr<data::ProducerDataStore> dataStore = {}, std::shared_ptr<data::DataClient> dataClient = {},
        std::shared_ptr<RuntimeAdmission> admission = {}
    );

    /** @brief 监听启动前串行装配一次；正式宿主传入共用activity及真实RPC/数据尾部。 */
    void ConfigureObservation(PluginRuntimeObservation observation);
    void Probe(
        google::protobuf::RpcController* controller, const v4::ProbeRequest* request, v4::ProbeResponse* response,
        google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
        execution::v4::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest*, execution::v4::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest*, execution::v4::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    PluginRuntime* m_runtime;
    WorkflowRuntime* m_workflow;
    std::string m_instanceId;
    std::string m_instanceName;
    PluginAdvertisement m_advertisement;
    execution_contract::TaskExecutionAuthorizer m_authorize;
    std::shared_ptr<ExecutionTracker> m_executions;
    std::shared_ptr<data::ProducerDataStore> m_dataStore;
    std::shared_ptr<data::DataClient> m_dataClient;
    std::shared_ptr<RuntimeAdmission> m_admission;
    std::optional<PluginRuntimeObservation> m_observation;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
