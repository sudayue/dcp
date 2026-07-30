/**
 * @file PluginSnapshotBuilder.h
 * @brief 从实时 Plugin Directory 构建 Worker 快照投影
 */

#ifndef DCP_WORKER_PLUGIN_SNAPSHOT_PLUGIN_SNAPSHOT_BUILDER_H
#define DCP_WORKER_PLUGIN_SNAPSHOT_PLUGIN_SNAPSHOT_BUILDER_H

#include <cstdint>
#include <string>
#include <vector>

#include "Plugin/Directory/PluginDirectory.h"
#include "worker_control.pb.h"

namespace dcp {

struct WorkerPluginProjection
{
    std::uint64_t sourceGeneration = 0;                    ///< Plugin 目录来源代次
    std::vector<dcp::v1::PluginInstanceSnapshot> plugins;  ///< 当前有效 Plugin 实例快照
    std::vector<std::string> supportedRouteKeys;           ///< 当前支持的 route_key 集合
};

/**
 * @class PluginSnapshotBuilder
 * @brief 在 Directory 的一次一致性捕获上生成 Worker 插件快照
 */
class PluginSnapshotBuilder
{
public:
    /**
     * @brief 从 Directory 的不可变一致性捕获构建完整插件投影
     * @param directorySnapshot Directory 已完成租约维护的捕获结果
     * @return generation、实例描述和规范 route 集合
     */
    WorkerPluginProjection Build(const PluginDirectorySnapshot& directorySnapshot) const;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_SNAPSHOT_PLUGIN_SNAPSHOT_BUILDER_H
