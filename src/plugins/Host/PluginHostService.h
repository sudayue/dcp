/**
 * @file PluginHostService.h
 * @brief 模型管理插件的 brpc 服务实现，将 RPC 调用桥接到 HostExecutor
 */

#ifndef DCP_PLUGIN_HOST_SERVICE_H
#define DCP_PLUGIN_HOST_SERVICE_H

#include <memory>
#include <string>

#include "plugins/Core/Execution/ExecutionStore.h"
#include "plugins/Host/Executor/HostExecutor.h"
#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 源码 Host 插件运行时服务
 *
 * 持有 HostExecutor 实例，将 brpc PluginRuntimeService 的 Handshake/Execute/HealthCheck
 * 调用转发到 HostExecutor 的对应方法。
 */
class PluginHostService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    /**
     * @brief 创建使用权威 Host 路由的运行时服务
     * @param executor 已成功加载的 Host 执行器（所有权转移）
     * @param instanceId 本次插件进程启动的实例身份
     */
    PluginHostService(std::unique_ptr<dcp::plugin::HostExecutor> executor, std::string instanceId);
    ~PluginHostService() override = default;

    /**
     * @brief 校验 Worker 与当前插件实例的握手信息
     */
    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 同步执行插件计算
     */
    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    /**
     * @brief 提交异步插件作业
     */
    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 查询异步插件作业
     */
    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 检查插件健康状态
     */
    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

private:
    ExecutionOutcome ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson);

    std::unique_ptr<dcp::plugin::HostExecutor> m_executor;
    std::string m_routeKey;
    std::string m_instanceId;
    std::unique_ptr<ExecutionStore> m_executionStore;
};

}  // namespace dcp

#endif  // DCP_PLUGIN_HOST_SERVICE_H
