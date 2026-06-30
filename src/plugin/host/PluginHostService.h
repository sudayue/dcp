/**
 * @file PluginHostService.h
 * @brief PluginHost 的 brpc 服务实现，将 RPC 调用桥接到 IPlugin
 *
 * 直接实现 PluginRuntimeService，桥接 brpc RPC 到 IPlugin。
 * Handshake 使用 PluginManifest 信息，Execute 桥接 protobuf ↔ IPlugin::Execute。
 */

#ifndef DCP_COMMON_PLUGIN_HOST_PLUGIN_HOST_SERVICE_H
#define DCP_COMMON_PLUGIN_HOST_PLUGIN_HOST_SERVICE_H

#include <memory>

#include "plugin/IPlugin.h"
#include "plugin/PluginManifest.h"
#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 通用插件宿主服务
 *
 * 持有 IPlugin 实例，将 brpc PluginRuntimeService 的 Handshake/Execute/HealthCheck
 * 调用转发到 IPlugin 的对应方法。
 */
class PluginHostService : public dcp::plugin::v1::PluginRuntimeService {
public:
    /**
     * @param plugin 插件实例（所有权转移）
     * @param manifest 插件清单（从 plugin.yaml 加载）
     */
    PluginHostService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin,
                      const PluginManifest& manifest);
    ~PluginHostService() override = default;

    /// 握手：返回 pluginId、版本、算法列表
    void Handshake(google::protobuf::RpcController* controller,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override;

    /// 执行算法：protobuf → IPlugin::Execute → protobuf
    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;

    /// 健康检查：调用 IPlugin::IsHealthy
    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response,
                     google::protobuf::Closure* done) override;

private:
    std::unique_ptr<IPlugin, DestroyPluginFunc> m_plugin;
    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_HOST_PLUGIN_HOST_SERVICE_H
