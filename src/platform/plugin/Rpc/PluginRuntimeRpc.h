/** @file PluginRuntimeRpc.h
 * @brief v3 插件执行与 Probe 的协议适配。
 */
#ifndef DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H

#include <string>

#include "common/Plugin/PluginDescriptor.h"
#include "plugin_runtime_v3.pb.h"

namespace dcp::plugin {

class PluginRuntime;

/** @brief 固定描述与实例只在装配时提供；业务解析由同步执行器负责。 */
class PluginRuntimeRpc final : public v3::PluginRuntimeService
{
public:
    /** @brief 借用 Runtime；描述必须与实际容量一致，Runtime 寿命须覆盖所有 RPC。 */
    PluginRuntimeRpc(PluginRuntime& runtime, PluginDescriptor descriptor, std::string instanceName);

    void Probe(
        google::protobuf::RpcController* controller, const v3::ProbeRequest* request, v3::ProbeResponse* response,
        google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v3::ExecuteRequest* request,
        execution::v3::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;

private:
    PluginRuntime& m_runtime;
    PluginDescriptor m_descriptor;
    std::string m_instanceName;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
