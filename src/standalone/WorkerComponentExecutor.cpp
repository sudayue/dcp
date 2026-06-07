/**
 * @file WorkerComponentExecutor.cpp
 * @brief WorkerComponentExecutor 实现
 */

#include "WorkerComponentExecutor.h"

#include "WorkerComponent.h"
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

WorkerComponentExecutor::WorkerComponentExecutor(WorkerComponent* worker) : m_worker(worker) {}

bool WorkerComponentExecutor::Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                                       dcp::plugin::v1::PluginExecuteResponse* response)
{
    if (!request) {
        ERRLOG("WorkerComponentExecutor::Execute: null request");
        return false;
    }
    if (!response) {
        ERRLOG("WorkerComponentExecutor::Execute: null response");
        return false;
    }
    if (!m_worker) {
        ERRLOG("WorkerComponentExecutor::Execute: null m_worker");
        return false;
    }

    // 路由优先级：id ≥ 0 > plugin_id 非空 > 参数缺失错误
    std::string pluginId;

    if (request->id() >= 0) {
        auto found = m_worker->FindPluginIdById(request->id());
        if (!found.has_value()) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for id: " + std::to_string(request->id()));
            return false;
        }
        pluginId = *found;
    } else if (!request->plugin_id().empty()) {
        if (!m_worker->HasModel(request->plugin_id())) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for plugin_id: " + request->plugin_id());
            return false;
        }
        pluginId = request->plugin_id();
    } else {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("id/plugin_id required");
        return false;
    }

    return m_worker->Execute(pluginId, request->algorithm(), request->payload_json(), response);
}

bool WorkerComponentExecutor::HasAlgorithm(const std::string& /*algorithm*/) const
{
    // 透传代理：不校验算法是否存在，由 Worker 端校验
    return true;
}

std::vector<std::string> WorkerComponentExecutor::ListAlgorithms() const
{
    // 透传代理：不维护算法列表
    return {};
}

std::vector<PluginMeta> WorkerComponentExecutor::ListModelMetas() const
{
    return m_worker ? m_worker->ListModelMetas() : std::vector<PluginMeta>{};
}

}  // namespace dcp
