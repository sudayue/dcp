/**
 * @file LocalJobExecutor.cpp
 * @brief 本地作业执行器实现
 */

#include "LocalJobExecutor.h"

namespace dcp {

LocalJobExecutor::LocalJobExecutor(PluginRuntime* runtime)
    : m_runtime(runtime) {}

bool LocalJobExecutor::Execute(const std::string& jobId,
                                const std::string& algorithm,
                                const std::string& payloadJson,
                                const std::string& outputDir,
                                JobExecutionResult* result) {
    if (!m_runtime) {
        result->code = 500;
        result->message = "plugin runtime not initialized";
        result->success = false;
        return false;
    }

    if (!m_runtime->HasAlgorithm(algorithm)) {
        result->code = 4004;
        result->message = "unknown algorithm: " + algorithm;
        result->success = false;
        return false;
    }

    PluginExecutionResult pluginResult;
    bool executed = m_runtime->Execute(algorithm, jobId, payloadJson, outputDir, &pluginResult);

    result->code = pluginResult.code;
    result->message = pluginResult.message;
    result->success = executed && pluginResult.code == 0;

    if (result->success) {
        result->resultFilename = pluginResult.resultFilename;
        result->resultData = pluginResult.resultData;
        result->hasFilename = !pluginResult.resultFilename.empty();
    }

    return executed;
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
