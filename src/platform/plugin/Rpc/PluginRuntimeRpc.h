/** @file PluginRuntimeRpc.h
 * @brief v4 插件执行与 Probe 的协议适配。
 */
#ifndef DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
#define DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H

#include <string>

#include "common/Plugin/PluginDescriptor.h"
#include "plugin_runtime_v4.pb.h"

namespace dcp::plugin {

class PluginRuntime;

/** @brief 固定描述与实例只在装配时提供；业务解析由同步执行器负责。 */
class PluginRuntimeRpc final : public v4::PluginRuntimeService
{
public:
    /** @brief 借用 Runtime；描述必须与实际容量一致，Runtime 寿命须覆盖所有 RPC。 */
    PluginRuntimeRpc(
        PluginRuntime& runtime, PluginDescriptor descriptor, std::string instanceName,
        std::optional<PluginInstancePolicy> policy = std::nullopt
    );

    void Probe(
        google::protobuf::RpcController* controller, const v4::ProbeRequest* request, v4::ProbeResponse* response,
        google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
        execution::v4::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;

private:
    PluginRuntime& m_runtime;
    std::string m_instanceName;
    PluginAdvertisement m_advertisement;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGIN_RPC_PLUGIN_RUNTIME_RPC_H
