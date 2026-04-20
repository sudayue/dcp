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

bool PluginRuntimeInProcess::Execute(const std::string& algorithm,
                                      const std::string& requestId,
                                      const std::string& payloadJson,
                                      const std::string& outputDir,
                                      PluginExecutionResult* result) {
    // requestId 在进程内模式下暂不使用，但保留参数以便日志追踪
    (void)requestId;

    const auto* info = AlgorithmRegistry::Instance().GetAlgorithm(algorithm);
    if (!info) {
        result->code = kPluginErrorUnknownAlgorithm;
        result->message = "unknown algorithm: " + algorithm;
        return false;
    }

    std::string outputPath;
    std::string outputFilename;

    int rc = info->execute(payloadJson, outputDir, &outputPath, &outputFilename);

    if (rc != 0) {
        result->code = kPluginErrorBusinessError;
        result->message = "algorithm execute failed with code " + std::to_string(rc);
        return false;
    }

    result->code = 0;
    result->message = "ok";
    result->resultType = dcp::plugin::v1::PLUGIN_RESULT_TYPE_FILE_REF;
    result->resultPath = outputPath;
    result->resultFilename = outputFilename;
    return true;
}

}  // namespace dcp
