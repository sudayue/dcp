/**
 * @file PluginServiceBase.h
 * @brief 插件服务基类，提供 Handshake/HealthCheck 默认实现
 *
 * 插件作者只需继承 PluginServiceBase 并实现 Execute() 即可。
 * Handshake 自动校验协议版本并返回 PluginManifest 中的元信息；
 * HealthCheck 默认返回 ok。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_SERVICE_BASE_H
#define DCP_COMMON_PLUGIN_PLUGIN_SERVICE_BASE_H

#include "PluginManifest.h"
#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 插件 RPC 服务基类，实现 Handshake 与 HealthCheck 公共逻辑
 *
 * 派生类只需覆盖 Execute()。构造函数接受 PluginManifest，
 * Handshake 自动使用 manifest 中的 plugin_id、plugin_version、
 * protocol_version 和 algorithms 响应 Worker 的校验请求。
 */
class PluginServiceBase : public dcp::plugin::v1::PluginRuntimeService {
public:
    explicit PluginServiceBase(const PluginManifest& manifest);
    ~PluginServiceBase() override = default;

    void Handshake(google::protobuf::RpcController* controller,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response,
                     google::protobuf::Closure* done) override;

    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override = 0;

protected:
    const PluginManifest& GetManifest() const { return m_manifest; }

private:
    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_SERVICE_BASE_H
