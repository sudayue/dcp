/**
 * @file LocalJobExecutor.cpp
 * @brief 本地作业执行器实现
 */

#include "LocalJobExecutor.h"

namespace dcp {

LocalJobExecutor::LocalJobExecutor(PluginRuntime* runtime)
    : m_runtime(runtime) {}

bool LocalJobExecutor::Execute(const google::protobuf::Message& request,
                                google::protobuf::Message& response) {
    auto& req = static_cast<const dcp::plugin::v1::PluginExecuteRequest&>(request);

    if (!m_runtime) {
        auto* resp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(&response);
        resp->set_code(500);
        resp->set_message("plugin runtime not initialized");
        return false;
    }

    if (!m_runtime->HasAlgorithm(req.algorithm())) {
        auto* resp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(&response);
        resp->set_code(4004);
        resp->set_message("unknown algorithm: " + req.algorithm());
        return false;
    }

    return m_runtime->Execute(request, &response);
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
