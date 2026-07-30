/**
 * @file WorkerSnapshotState.h
 * @brief Worker 可重放一致性快照状态
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_STATE_H
#define DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_STATE_H

#include <cstdint>
#include <string>
#include <vector>

#include <bthread/mutex.h>

#include "Task/ExecutionCapacity.h"
#include "worker_control.pb.h"

namespace dcp {

class WorkerSnapshotState
{
public:
    /** @brief 创建快照物化状态 @param endpoint Worker endpoint @param workerInstanceId Worker 进程实例 ID */
    WorkerSnapshotState(std::string endpoint, std::string workerInstanceId);

    /** @brief 按来源代次更新插件投影 @return 内容发生变化时返回 true */
    bool UpdatePlugins(std::uint64_t sourceGeneration, std::vector<dcp::v1::PluginInstanceSnapshot> plugins,
                       std::vector<std::string> supportedRouteKeys);
    /** @brief 按来源代次更新负载投影 @return 内容发生变化时返回 true */
    bool UpdateLoad(const LoadSnapshot& loadSnapshot);
    /** @brief 在单一锁域内捕获可重放快照 @return revision 与内容一致的请求 */
    dcp::v1::ReportWorkerSnapshotRequest Capture() const;

private:
    mutable bthread::Mutex m_mutex;
    std::string m_endpoint;
    std::string m_workerInstanceId;
    std::uint64_t m_revision = 0;
    std::uint64_t m_pluginSourceGeneration = 0;
    std::uint64_t m_loadSourceGeneration = 0;
    bool m_pluginSourceInitialized = false;
    bool m_loadSourceInitialized = false;
    std::vector<dcp::v1::PluginInstanceSnapshot> m_plugins;
    std::vector<std::string> m_supportedRouteKeys;
    std::size_t m_activeTasks = 0;
    std::size_t m_maxTasks = 0;
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_STATE_H
