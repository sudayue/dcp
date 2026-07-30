/**
 * @file WorkerSnapshotState.cpp
 * @brief Worker 可重放一致性快照状态实现
 */

#include "WorkerSnapshotState.h"

#include <algorithm>
#include <utility>

namespace dcp {
namespace {

void CanonicalizePlugins(std::vector<dcp::v1::PluginInstanceSnapshot>* plugins)
{
    std::sort(plugins->begin(), plugins->end(), [](const auto& left, const auto& right) {
        if (left.route_key() != right.route_key()) {
            return left.route_key() < right.route_key();
        }
        return left.instance_id() < right.instance_id();
    });
}

bool PluginsEqual(const std::vector<dcp::v1::PluginInstanceSnapshot>& left,
                  const std::vector<dcp::v1::PluginInstanceSnapshot>& right)
{
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].SerializeAsString() != right[index].SerializeAsString()) {
            return false;
        }
    }
    return true;
}

}  // namespace

WorkerSnapshotState::WorkerSnapshotState(std::string endpoint, std::string workerInstanceId)
    : m_endpoint(std::move(endpoint)), m_workerInstanceId(std::move(workerInstanceId))
{
}

bool WorkerSnapshotState::UpdatePlugins(std::uint64_t sourceGeneration,
                                        std::vector<dcp::v1::PluginInstanceSnapshot> plugins,
                                        std::vector<std::string> supportedRouteKeys)
{
    CanonicalizePlugins(&plugins);
    std::sort(supportedRouteKeys.begin(), supportedRouteKeys.end());
    supportedRouteKeys.erase(std::unique(supportedRouteKeys.begin(), supportedRouteKeys.end()),
                             supportedRouteKeys.end());
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_pluginSourceInitialized && sourceGeneration <= m_pluginSourceGeneration) {
        return false;
    }
    m_pluginSourceInitialized = true;
    m_pluginSourceGeneration = sourceGeneration;
    if (PluginsEqual(m_plugins, plugins) && m_supportedRouteKeys == supportedRouteKeys) {
        return false;
    }
    m_plugins = std::move(plugins);
    m_supportedRouteKeys = std::move(supportedRouteKeys);
    ++m_revision;
    return true;
}

bool WorkerSnapshotState::UpdateLoad(const LoadSnapshot& loadSnapshot)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_loadSourceInitialized && loadSnapshot.sourceGeneration <= m_loadSourceGeneration) {
        return false;
    }
    m_loadSourceInitialized = true;
    m_loadSourceGeneration = loadSnapshot.sourceGeneration;
    if (m_activeTasks == loadSnapshot.activeTasks && m_maxTasks == loadSnapshot.maxTasks) {
        return false;
    }
    m_activeTasks = loadSnapshot.activeTasks;
    m_maxTasks = loadSnapshot.maxTasks;
    ++m_revision;
    return true;
}

dcp::v1::ReportWorkerSnapshotRequest WorkerSnapshotState::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint(m_endpoint);
    request.set_worker_instance_id(m_workerInstanceId);
    request.set_revision(m_revision);
    request.set_active_tasks(static_cast<std::uint32_t>(m_activeTasks));
    request.set_max_tasks(static_cast<std::uint32_t>(m_maxTasks));
    for (const auto& routeKey : m_supportedRouteKeys) {
        request.add_supported_route_keys(routeKey);
    }
    for (const auto& plugin : m_plugins) {
        request.add_plugins()->CopyFrom(plugin);
    }
    return request;
}

}  // namespace dcp
