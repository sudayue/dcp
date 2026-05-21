/**
 * @file LocalJobExecutor.cpp
 * @brief 本地作业执行器实现
 */

#include "LocalJobExecutor.h"

#include "algorithm/AlgorithmRegistry.h"
#include "plugin/PluginConstants.h"

namespace dcp {

LocalJobExecutor::LocalJobExecutor(PluginRuntime* runtime)
    : m_runtime(runtime) {}

bool LocalJobExecutor::Execute(const google::protobuf::Message* request,
                                google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }
    auto* execReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    // 运行时类型校验（生产环境不依赖 assert）
    if (request->GetDescriptor() != dcp::plugin::v1::PluginExecuteRequest::descriptor() ||
        response->GetDescriptor() != dcp::plugin::v1::PluginExecuteResponse::descriptor()) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("internal type mismatch");
        return false;
    }

    if (!m_runtime) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime not initialized");
        return false;
    }

    if (!m_runtime->HasAlgorithm(execReq->algorithm())) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("unknown algorithm: " + execReq->algorithm());
        return false;
    }

    // 如果算法注册了 ParsePayload，对 JSON 字符串做预转换
    std::unique_ptr<dcp::plugin::v1::PluginExecuteRequest> convertedReq;
    const dcp::plugin::v1::PluginExecuteRequest* actualReq = execReq;

    auto algoInfo = AlgorithmRegistry::Instance().GetAlgorithm(execReq->algorithm());
    if (algoInfo.has_value() && algoInfo->ParsePayload) {
        convertedReq = std::make_unique<dcp::plugin::v1::PluginExecuteRequest>(*execReq);
        std::string transformedJson;
        if (!algoInfo->ParsePayload(execReq->payload_json(), &transformedJson)) {
            pluginResp->set_code(kPluginErrorBusinessError);
            pluginResp->set_message("failed to parse payload");
            return false;
        }
        convertedReq->set_payload_json(transformedJson);
        actualReq = convertedReq.get();
    }

    return m_runtime->Execute(actualReq, pluginResp);
}

bool LocalJobExecutor::HasAlgorithm(const std::string& algorithm) const {
    return m_runtime && m_runtime->HasAlgorithm(algorithm);
}

std::vector<std::string> LocalJobExecutor::ListAlgorithms() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->ListAlgorithms();
}

}  // namespace dcp
