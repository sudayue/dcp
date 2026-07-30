/**
 * @file PluginHostService.h
 * @brief 模型管理插件的 brpc 服务实现，将 RPC 调用桥接到 IPlugin
 *
 * 直接实现 PluginRuntimeService，桥接 brpc RPC 到 IPlugin。
 * Handshake 使用 PluginManifest 信息，Execute 桥接 protobuf ↔ IPlugin::Execute。
 */

#ifndef DCP_PLUGIN_HOST_SERVICE_H
#define DCP_PLUGIN_HOST_SERVICE_H

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

#include "plugins/Core/Execution/ExecutionStore.h"
#include "plugins/IPlugin.h"
#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 源码 Host 插件运行时服务
 *
 * 持有 IPlugin 实例，将 brpc PluginRuntimeService 的 Handshake/Execute/HealthCheck
 * 调用转发到 IPlugin 的对应方法。
 */
class PluginHostService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    /**
     * @brief 创建使用权威 Host 路由的运行时服务
     * @param plugin 插件实例（所有权转移）
     * @param manifest 插件清单（从 plugin.yaml 加载）
     * @param routeKey 宿主根据权威 plugin_id 生成的正式路由
     * @param instanceId 本次插件进程启动的实例身份
     * @param metadataDigest 插件调用契约摘要
     */
    PluginHostService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin, const PluginManifest& manifest,
                      std::string routeKey, std::string instanceId, std::string metadataDigest);
    ~PluginHostService() override = default;

    /// 握手：返回 route_key、版本、算法列表
    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    /// 同步计算：protobuf → IPlugin::Execute → protobuf
    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    /** @brief 幂等启动异步 Execution */
    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    /** @brief 查询异步 Execution 状态 */
    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    /// 健康检查：调用 IPlugin::IsHealthy
    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

private:
    bool AcquireExecutionSlot();
    void ReleaseExecutionSlot();
    ExecutionOutcome ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson);

    std::unique_ptr<IPlugin, DestroyPluginFunc> m_plugin;
    PluginManifest m_manifest;
    std::string m_routeKey;
    std::string m_instanceId;
    std::string m_metadataDigest;
    std::mutex m_executionMutex;
    std::condition_variable m_executionCondition;
    size_t m_activeExecutions = 0;
    size_t m_waitingExecutions = 0;
    std::unique_ptr<ExecutionStore> m_executionStore;
};

}  // namespace dcp

#endif  // DCP_PLUGIN_HOST_SERVICE_H
