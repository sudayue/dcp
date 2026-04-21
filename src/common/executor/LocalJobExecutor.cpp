/**
 * @file LocalJobExecutor.cpp
 * @brief 本地作业执行器实现
 */

#include "LocalJobExecutor.h"

namespace dcp {

LocalJobExecutor::LocalJobExecutor(PluginRuntime* runtime)
    : m_runtime(runtime) {}

bool LocalJobExecutor::Execute(const google::protobuf::Message* request,
                                google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }
    auto& pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest&>(*request);

    if (!m_runtime) {
        auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
        pluginResp->set_code(500);
        pluginResp->set_message("plugin runtime not initialized");
        return false;
    }

    if (!m_runtime->HasAlgorithm(pluginReq.algorithm())) {
        auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
        pluginResp->set_code(4004);
        pluginResp->set_message("unknown algorithm: " + pluginReq.algorithm());
        return false;
    }

    return m_runtime->Execute(request, response);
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
