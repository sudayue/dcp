/**
 * @file ModelManagerService.h
 * @brief ModelManager 的 PluginRuntimeService 实现 - 直接持有 dcp::ModelLoader
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_SERVICE_H
#define DCP_PLUGINS_MODEL_MANAGER_SERVICE_H

#include <memory>
#include <string>
#include <vector>

#include "plugins/Execution/ExecutionStore.h"
#include "plugin_runtime.pb.h"

#include "ModelLoader.h"

namespace dcp {

class ModelManagerService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    /// 接管 loader 所有权；从 loader 读取 route_key(model/{catalog_id})/version/algorithms 等供 Handshake 使用
    ModelManagerService(std::unique_ptr<ModelLoader> loader, std::string instanceId, std::string metadataDigest);
    ~ModelManagerService() override = default;

    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

private:
    ExecutionOutcome ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson);

    std::unique_ptr<ModelLoader> m_loader;

    std::string m_routeKey;
    std::string m_pluginVersion;
    std::string m_modelInfoJson;
    int m_catalogId;
    std::vector<std::string> m_algorithms;
    std::string m_instanceId;
    std::string m_metadataDigest;
    std::unique_ptr<ExecutionStore> m_executionStore;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_SERVICE_H
