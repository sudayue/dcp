/**
 * @file PluginRuntimeV2Adapter.h
 * @brief Plugin Runtime v2 RPC Adapter
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_RUNTIME_V2_ADAPTER_H
#define DCP_PLUGINS_CORE_PLUGIN_RUNTIME_V2_ADAPTER_H

#include "plugin_runtime_v2.pb.h"

namespace dcp::plugin {

class PluginRuntime;

/** @brief 将 v2 Probe/Calculate RPC 映射到唯一 PluginRuntime */
class PluginRuntimeV2Adapter final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    explicit PluginRuntimeV2Adapter(PluginRuntime& runtime) noexcept;

    /** @brief 返回 Runtime 的 PluginKey、名称和 instance_id */
    void Probe(google::protobuf::RpcController* controller, const dcp::plugin::v2::ProbeRequest* request,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override;

    /** @brief 将 v2 Calculate 委托给共享同步执行 seam */
    void Calculate(google::protobuf::RpcController* controller, const dcp::plugin::v2::PluginCalculateRequest* request,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override;

private:
    PluginRuntime& m_runtime;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_RUNTIME_V2_ADAPTER_H
