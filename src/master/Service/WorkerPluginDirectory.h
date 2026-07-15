/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file WorkerPluginDirectory.h
 * @brief Master 侧 Worker 插件快照目录
 */

#ifndef DCP_MASTER_SERVICE_WORKER_PLUGIN_DIRECTORY_H
#define DCP_MASTER_SERVICE_WORKER_PLUGIN_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <bthread/mutex.h>

#include "scheduler.pb.h"

namespace dcp {

/** @brief Worker 上报的完整插件快照 */
struct WorkerPluginSnapshot
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t revision = 0;
    std::vector<dcp::v1::PluginInfo> plugins;
};

enum class SnapshotApplyStatus
{
    kApplied,
    kDuplicate,
    kStale,
    kConflict,
    kInvalid,
};

/** @brief 快照应用结果 */
struct SnapshotApplyResult
{
    SnapshotApplyStatus status = SnapshotApplyStatus::kInvalid;
    std::string message;

    /** @brief 是否接受该快照 */
    bool IsAccepted() const;
};

/** @brief 插件亲和调度选出的 Worker */
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t snapshotRevision = 0;
};

/** @brief catalog id 解析结果 */
struct CatalogResolution
{
    enum class Status
    {
        kResolved,
        kNotFound,
        kConflict,
    };

    Status status = Status::kNotFound;
    std::string pluginId;
};

/**
 * @brief 保存最新 Worker 插件快照并提供插件亲和选择
 *
 * 本模块只维护实时可用性，不读取 SQLite 或 workers.list。旧 revision 不得覆盖
 * 新状态；Worker 实例变化会原子清除旧实例快照。
 */
class WorkerPluginDirectory
{
public:
    explicit WorkerPluginDirectory(std::chrono::milliseconds snapshotTtl = std::chrono::milliseconds(45000));

    WorkerPluginDirectory(const WorkerPluginDirectory&) = delete;
    WorkerPluginDirectory& operator=(const WorkerPluginDirectory&) = delete;

    /** @brief 登记 Worker 实例；新实例会清空同 endpoint 的旧快照 */
    void RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 仅匹配当前实例时注销 Worker */
    bool UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 幂等应用全量插件快照 */
    SnapshotApplyResult ApplySnapshot(const WorkerPluginSnapshot& snapshot);

    /** @brief 为插件选择未被排除的有效 Worker，使用逐插件轮询 */
    std::optional<WorkerDispatchTarget> Select(const std::string& pluginId,
                                               const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 解析 catalog id；冲突时不返回任一插件 */
    CatalogResolution ResolveCatalogId(int catalogId) const;

    /** @brief 聚合算法及有效 Worker 数量 */
    std::vector<std::pair<std::string, int>> ListAlgorithms() const;

    /** @brief 聚合实时可用插件描述，按 plugin_id 去重 */
    std::vector<dcp::v1::PluginInfo> ListPlugins() const;

    /** @brief 当前 Worker 会话数 */
    std::size_t WorkerCount() const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::uint64_t revision = 0;
        std::vector<dcp::v1::PluginInfo> plugins;
        std::chrono::steady_clock::time_point updatedAt;
        bool hasSnapshot = false;
    };

    bool IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const;
    static bool SnapshotsEqual(const std::vector<dcp::v1::PluginInfo>& left,
                               const std::vector<dcp::v1::PluginInfo>& right);
    bool HasCatalogConflict(const WorkerPluginSnapshot& snapshot) const;

    std::chrono::milliseconds m_snapshotTtl;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::unordered_map<std::string, std::size_t> m_roundRobinCursor;
};

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_WORKER_PLUGIN_DIRECTORY_H
