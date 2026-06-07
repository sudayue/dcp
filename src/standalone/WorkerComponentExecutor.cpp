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

    const std::string& algorithm = request->algorithm();

    // 先尝试 algorithm 作为 model_id 查路由
    std::string pluginId;
    if (m_worker->HasModel(algorithm)) {
        pluginId = algorithm;
    } else {
        // 尝试通过 function 名查找对应的 model_id
        auto found = m_worker->FindModelByFunction(algorithm);
        if (found.has_value()) {
            pluginId = *found;
        } else {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no model registered for: " + algorithm);
            return false;
        }
    }

    return m_worker->Execute(pluginId, algorithm, request->payload_json(), response);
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
