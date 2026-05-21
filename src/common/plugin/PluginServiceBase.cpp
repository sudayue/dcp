/**
 * @file PluginServiceBase.cpp
 * @brief 插件服务基类默认实现
 */

#include "PluginServiceBase.h"

#include <brpc/closure_guard.h>

#include "PluginConstants.h"

namespace dcp {

PluginServiceBase::PluginServiceBase(const PluginManifest& manifest)
    : m_manifest(manifest) {}

void PluginServiceBase::Handshake(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginHandshakeRequest* request,
                                  dcp::plugin::v1::PluginHandshakeResponse* response,
                                  google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != m_manifest.protocolVersion) {
        response->set_code(kPluginErrorProtocolMismatch);
        response->set_message("protocol version mismatch");
        response->set_protocol_version(m_manifest.protocolVersion);
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_message("ok");
    response->set_protocol_version(m_manifest.protocolVersion);
    response->set_plugin_id(m_manifest.pluginId);
    response->set_plugin_version(m_manifest.pluginVersion);
    for (const auto& algo : m_manifest.algorithms) {
        response->add_algorithms(algo);
    }
}

void PluginServiceBase::HealthCheck(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                    dcp::plugin::v1::PluginHealthCheckResponse* response,
                                    google::protobuf::Closure* done) {
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);
    response->set_code(kPluginErrorOk);
    response->set_message("ok");
}

}  // namespace dcp
