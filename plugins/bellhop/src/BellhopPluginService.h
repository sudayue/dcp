/**
 * @file BellhopPluginService.h
 * @brief Bellhop brpc 插件服务定义
 */

#ifndef DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
#define DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H

#include "plugin_runtime.pb.h"

namespace dcp {

class BellhopPluginServiceImpl : public dcp::plugin::v1::PluginRuntimeService {
public:
    void Handshake(google::protobuf::RpcController* controller,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override;

    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response,
                     google::protobuf::Closure* done) override;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
