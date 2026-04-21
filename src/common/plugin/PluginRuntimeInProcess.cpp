/**
 * @file PluginRuntimeInProcess.cpp
 * @brief 进程内插件运行时实现
 */

#include "PluginRuntimeInProcess.h"
#include "PluginConstants.h"
#include "algorithm/AlgorithmRegistry.h"

namespace dcp {

bool PluginRuntimeInProcess::LoadFromDirectory(const std::string& pluginRootDir) {
    // 单机模式下，算法通过静态注册，忽略 pluginRootDir
    (void)pluginRootDir;

    // 检查是否有已注册的算法
    auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
    if (algorithms.empty()) {
        return false;
    }

    m_loaded = true;
    return true;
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

bool PluginRuntimeInProcess::Execute(const google::protobuf::Message& request,
                                      google::protobuf::Message* response) {
    auto& req = static_cast<const dcp::plugin::v1::PluginExecuteRequest&>(request);
    auto* resp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    const std::string& algorithm = req.algorithm();

    const auto* info = AlgorithmRegistry::Instance().GetAlgorithm(algorithm);
    if (!info) {
        resp->set_code(kPluginErrorUnknownAlgorithm);
        resp->set_message("unknown algorithm: " + algorithm);
        return false;
    }

    int rc = info->execute(request, response);

    if (rc != 0) {
        resp->set_code(kPluginErrorBusinessError);
        resp->set_message("algorithm execute failed with code " + std::to_string(rc));
        return false;
    }

    return true;
}

}  // namespace dcp
