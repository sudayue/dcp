/**
 * @file ModelHostService.h
 * @brief ModelHost 的 PluginRuntimeService 实现 - 持有 dcp::plugin::ModelExecutor
 */

#ifndef DCP_PLUGINS_MODEL_HOST_SERVICE_H
#define DCP_PLUGINS_MODEL_HOST_SERVICE_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugins/Core/Execution/ExecutionStore.h"
#include "plugin_runtime.pb.h"

#include "plugins/Model/Executor/ModelExecutor.h"

namespace dcp {

class ModelHostService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    /**
     * @brief 创建模型 RPC 服务并接管执行器所有权
     * @param executor 已成功加载的模型执行器
     * @param instanceId 本次进程 instance_id
     */
    ModelHostService(std::unique_ptr<dcp::plugin::ModelExecutor> executor, std::string instanceId);
    ~ModelHostService() override = default;

    /**
     * @brief 校验 Worker 与当前插件实例的握手信息
     */
    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 同步执行模型计算
     */
    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    /**
     * @brief 提交异步模型作业
     */
    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 查询异步模型作业
     */
    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 检查模型插件健康状态
     */
    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

private:
    bool ValidateInstance(const std::string& routeKey, const std::string& instanceId,
                          dcp::v1::OperationStatus* status) const;
    ExecutionOutcome ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson);

    std::unique_ptr<dcp::plugin::ModelExecutor> m_executor;

    std::string m_routeKey;
    std::string m_instanceId;
    std::unique_ptr<ExecutionStore> m_executionStore;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_SERVICE_H
