/**
 * @file BellhopPluginService.h
 * @brief Bellhop brpc 插件服务定义
 *
 * 实现 PluginRuntimeService：Handshake 与 plugin.yaml / PluginManifest 字段保持一致；
 * Execute 仅支持 bellhop-tl，输出 FILE_REF 结果路径。
 */

#ifndef DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
#define DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H

#include <string>
#include <vector>

#include "plugin_runtime.pb.h"

namespace dcp {

class BellhopPluginServiceImpl : public dcp::plugin::v1::PluginRuntimeService {
public:
    /**
     * @brief 构造函数
     * @param pluginId 插件标识，从 plugin.yaml 读取
     * @param pluginVersion 插件版本，从 plugin.yaml 读取
     * @param protocolVersion 协议版本，从 plugin.yaml 读取
     * @param algorithms 算法列表，从 plugin.yaml 读取
     */
    BellhopPluginServiceImpl(const std::string& pluginId,
                              const std::string& pluginVersion,
                              int protocolVersion,
                              const std::vector<std::string>& algorithms);

    /** 返回协议版本、plugin_id、版本号与算法列表，供 Worker 与 manifest 校验 */
    void Handshake(google::protobuf::RpcController* controller,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override;

    /** 执行 bellhop-tl；成功时填充 FILE_REF 与输出文件路径 */
    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response,
                     google::protobuf::Closure* done) override;

private:
    std::string m_pluginId;
    std::string m_pluginVersion;
    int m_protocolVersion = 0;
    std::vector<std::string> m_algorithms;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_PLUGIN_SERVICE_H
