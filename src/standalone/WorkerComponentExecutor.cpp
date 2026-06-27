/**
 * @file WorkerComponentExecutor.cpp
 * @brief WorkerComponentExecutor 实现
 *
 * 将 JobExecutor 接口适配到 WorkerComponent（PluginRuntime）接口。
 */

#include "WorkerComponentExecutor.h"

#include "WorkerComponent.h"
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

    return m_worker->Execute(request, response);
}

bool WorkerComponentExecutor::HasAlgorithm(const std::string& algorithm) const
{
    return m_worker ? m_worker->HasAlgorithm(algorithm) : false;
}

std::vector<std::string> WorkerComponentExecutor::ListAlgorithms() const
{
    return m_worker ? m_worker->ListAlgorithms() : std::vector<std::string>{};
}

std::vector<PluginMeta> WorkerComponentExecutor::ListModelMetas() const
{
    return m_worker ? m_worker->ListModelMetas() : std::vector<PluginMeta>{};
}

}  // namespace dcp
