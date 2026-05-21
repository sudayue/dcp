/**
 * @file BellhopPluginService.h
 * @brief Bellhop 插件 RPC 服务
 *
 * 继承 PluginServiceBase，仅实现 Execute()；
 * Handshake / HealthCheck 由基类统一提供。
 */

#ifndef DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
#define DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H

#include "plugin/PluginServiceBase.h"

namespace dcp {

class BellhopPluginServiceImpl : public PluginServiceBase {
public:
    explicit BellhopPluginServiceImpl(const PluginManifest& manifest);

    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
