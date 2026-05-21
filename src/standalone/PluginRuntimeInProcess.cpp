/**
 * @file PluginRuntimeInProcess.cpp
 * @brief 进程内插件运行时实现
 */

#include "PluginRuntimeInProcess.h"

#include "plugin/PluginConstants.h"

#include "algorithm/AlgorithmRegistry.h"

namespace dcp {

bool PluginRuntimeInProcess::Load() {
    auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
    if (algorithms.empty()) {
        return false;
    }

    m_loaded = true;
    return true;
}

bool PluginRuntimeInProcess::LoadFromDirectory(const std::string& pluginRootDir) {
    (void)pluginRootDir;
    return Load();
}

void PluginRuntimeInProcess::StopAll() {
    m_loaded = false;
}

bool PluginRuntimeInProcess::HasAlgorithm(const std::string& algorithm) const {
    return AlgorithmRegistry::Instance().HasAlgorithm(algorithm);
}

std::vector<std::string> PluginRuntimeInProcess::ListAlgorithms() const {
    return AlgorithmRegistry::Instance().ListAlgorithms();
}

bool PluginRuntimeInProcess::Execute(const google::protobuf::Message* request,
                                      google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    const std::string& algorithm = pluginReq->algorithm();

    auto info = AlgorithmRegistry::Instance().GetAlgorithm(algorithm);
    if (!info.has_value()) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("unknown algorithm: " + algorithm);
        return false;
    }

    int rc = info->execute(request, response);

    if (rc != 0) {
        pluginResp->set_code(kPluginErrorBusinessError);
        pluginResp->set_message("algorithm execute failed with code " + std::to_string(rc));
        return false;
    }

    return true;
}

}  // namespace dcp
