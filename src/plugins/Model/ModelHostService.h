/**
 * @file ModelHostService.h
 * @brief ModelHost 的 PluginRuntimeService 实现 - 直接持有 dcp::ModelLoader
 */

#ifndef DCP_PLUGINS_MODEL_HOST_SERVICE_H
#define DCP_PLUGINS_MODEL_HOST_SERVICE_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugins/Core/Execution/ExecutionStore.h"
#include "plugin_runtime.pb.h"

#include "plugins/Model/Runtime/ModelLoader.h"

namespace dcp {

class ModelHostService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    /**
     * @brief 创建模型 RPC 服务并接管加载器所有权
     * @param loader 已成功加载的模型加载器
     * @param pluginId 权威 plugin_id
     * @param instanceId 本次进程 instance_id
     * @param metadataDigest 模型元数据摘要
     */
    ModelHostService(std::unique_ptr<ModelLoader> loader, std::int64_t pluginId, std::string instanceId,
                     std::string metadataDigest);
    ~ModelHostService() override = default;

    /**
     * @brief 校验 Worker 与当前插件实例的握手信息
     * @param controller RPC 控制器
     * @param request 握手请求
     * @param response 握手响应
     * @param done RPC 完成回调
     */
    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 同步执行模型计算
     * @param controller RPC 控制器
     * @param request 同步执行请求
     * @param response 同步执行响应
     * @param done RPC 完成回调
     */
    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    /**
     * @brief 提交异步模型作业
     * @param controller RPC 控制器
     * @param request 异步作业请求
     * @param response 作业受理响应
     * @param done RPC 完成回调
     */
    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 查询异步模型作业
     * @param controller RPC 控制器
     * @param request 作业查询请求
     * @param response 作业查询响应
     * @param done RPC 完成回调
     */
    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 检查模型插件健康状态
     * @param controller RPC 控制器
     * @param request 健康检查请求
     * @param response 健康检查响应
     * @param done RPC 完成回调
     */
    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

private:
    /**
     * @brief 校验请求是否指向当前插件实例
     * @param routeKey 请求路由键
     * @param instanceId 请求 instance_id
     * @param status 身份不匹配时写入的操作状态
     * @return 身份匹配时返回 true
     */
    bool ValidateInstance(const std::string& routeKey, const std::string& instanceId,
                          dcp::v1::OperationStatus* status) const;

    /**
     * @brief 执行异步作业并转换为执行存储结果
     * @param jobId 作业 ID
     * @param payloadJson 输入 JSON
     * @return 执行结果
     */
    ExecutionOutcome ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson);

    std::unique_ptr<ModelLoader> m_loader;

    std::string m_routeKey;
    std::string m_pluginVersion;
    std::vector<std::string> m_algorithms;
    std::string m_instanceId;
    std::string m_metadataDigest;
    std::unique_ptr<ExecutionStore> m_executionStore;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_SERVICE_H
