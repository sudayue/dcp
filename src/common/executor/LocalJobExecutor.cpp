/**
 * @file LocalJobExecutor.cpp
 * @brief 本地作业执行器实现
 */

#include "LocalJobExecutor.h"

#include "algorithm/AlgorithmRegistry.h"
#include "compat/MemoryCompat.h"
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

LocalJobExecutor::LocalJobExecutor(PluginRuntime* runtime)
    : m_runtime(runtime) {}

bool LocalJobExecutor::Execute(const dcp::plugin::v1::PluginExecuteRequest* execReq,
                                dcp::plugin::v1::PluginExecuteResponse* pluginResp) {
    if (!execReq || !pluginResp) {
        ERRLOG("LocalJobExecutor::Execute: null request or response pointer");
        return false;
    }

    if (!m_runtime) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime not initialized");
        return false;
    }

    // 如果算法注册了 ParsePayload，对 JSON 字符串做预转换
    std::unique_ptr<dcp::plugin::v1::PluginExecuteRequest> convertedReq;
    const dcp::plugin::v1::PluginExecuteRequest* actualReq = execReq;

    auto algoInfo = AlgorithmRegistry::Instance().GetAlgorithm(execReq->algorithm());
    if (algoInfo.has_value() && algoInfo->ParsePayload) {
        convertedReq = dcp::make_unique<dcp::plugin::v1::PluginExecuteRequest>(*execReq);
        std::string transformedJson;
        if (!algoInfo->ParsePayload(execReq->payload_json(), &transformedJson)) {
            ERRLOG("LocalJobExecutor: ParsePayload failed for algorithm=%s", execReq->algorithm().c_str());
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

std::vector<PluginMeta> LocalJobExecutor::ListModelMetas() const {
    // TODO: dlopen 模式不支持 ZIP 插件元数据查询。
    //       当前 ZIP 插件均走 PluginHost 外部进程路径（WorkerComponent），此路径暂不适用。
    return {};
}

}  // namespace dcp
