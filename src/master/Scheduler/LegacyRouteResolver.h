/**
 * @file LegacyRouteResolver.h
 * @brief 旧 plugin_id / model-id / algorithm 兼容层
 *
 * 收口所有基于 plugin_id 的遗留兼容逻辑：Worker 上报的 legacyPluginRoutes 与
 * compatibilityPlugins 在此存储与查询，MasterHttpGateway 旧 HTTP 路径与
 * ListModels/ListAlgorithms 经本模块解析。核心 WorkerDirectory 只维护 route_key，
 * 对 plugin_id 零感知。
 *
 * @section legacy_remove 删除时机
 * 外部调用方全部切到 route_key 后，整模块连同 MasterHttpGateway 旧路径分支、
 * kMasterRestfulMapping 旧路由、worker_control.proto 兼容字段一并删除（2.2）。
 */

#ifndef DCP_MASTER_SCHEDULER_LEGACY_ROUTE_RESOLVER_H
#define DCP_MASTER_SCHEDULER_LEGACY_ROUTE_RESOLVER_H

#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

#include "Application/Model/ModelIndex.h"
#include "Application/Plugin/PluginAvailabilityView.h"
#include "Scheduler/WorkerDirectory.h"
#include "worker_control.pb.h"

namespace dcp {

class WorkerDirectory;

/** @brief 旧 plugin_id 到 route_key 的兼容解析状态 */
enum class LegacyRouteLookupStatus
{
    kResolved,
    kNotFound,
    kAmbiguous,
};

/** @brief 旧 plugin_id 到 route_key 的兼容解析结果 */
struct LegacyRouteLookupResult
{
    LegacyRouteLookupStatus status = LegacyRouteLookupStatus::kNotFound;
    std::string routeKey;
};

/**
 * @brief 旧 plugin_id / model / algorithm 兼容解析器
 *
 * 持有 Worker 快照中的兼容字段（legacyPluginRoutes、compatibilityPlugins），
 * 提供 plugin_id->route_key 解析与模型/算法列举。新鲜度依赖 WorkerDirectory
 *（依赖方向 legacy->core，core 不感知 legacy）。
 */
class LegacyRouteResolver
{
public:
    explicit LegacyRouteResolver(WorkerDirectory* workerDirectory);

    /**
     * @brief 拆分应用 Worker 快照：先校验兼容字段，再应用 route_key 到 WorkerDirectory，
     *        接受时存储兼容字段。
     *
     * 编排 route_key 核心应用与兼容存储，供 WorkerControlGateway 与 StandaloneApp 复用。
     * 兼容校验失败按格式/冲突分别返回 kInvalid/kConflict，行为对齐原 ApplySnapshot。
     */
    SnapshotApplyResult ApplySnapshotWithCompat(const WorkerPluginSnapshot& snapshot);

    /** @brief 旧 plugin_id 解析为 route_key，歧义时拒绝猜测 */
    LegacyRouteLookupResult ResolvePluginRoute(const std::string& pluginId) const;

    /** @brief 列出有效 Worker 快照中的 ModelManager 模型 */
    std::vector<ModelDescriptor> ListModels() const;

    /** @brief 聚合有效 Worker 快照中的算法可用性 */
    std::vector<AlgorithmAvailability> ListAlgorithms() const;

    /** @brief Worker 会话注销时清除其兼容数据（冗余项亦由新鲜度过滤兜底） */
    void OnWorkerRemoved(const std::string& endpoint, const std::string& workerInstanceId);

private:
    enum class CompatValidationStatus
    {
        kValid,
        kInvalid,
        kConflict,
    };

    struct LegacyWorkerState
    {
        std::string instanceId;
        std::vector<dcp::v1::LegacyPluginRoute> legacyPluginRoutes;
        std::vector<dcp::v1::PluginInfo> compatibilityPlugins;
    };

    CompatValidationStatus ValidateCompat(const WorkerPluginSnapshot& snapshot) const;
    void ApplyCompat(const WorkerPluginSnapshot& snapshot);

    static bool IsValidPlugin(const dcp::v1::PluginInfo& plugin);
    static bool IsValidLegacyRoute(const dcp::v1::LegacyPluginRoute& legacyRoute,
                                   const std::vector<std::string>& supportedRouteKeys);
    bool HasModelConflict(const WorkerPluginSnapshot& snapshot) const;

    WorkerDirectory* m_workerDirectory = nullptr;  ///< 借用 MasterApp/StandaloneApp 持有的路由表，不参与所有权
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, LegacyWorkerState> m_workers;  ///< endpoint -> 兼容快照
};

}  // namespace dcp

#endif  // DCP_MASTER_SCHEDULER_LEGACY_ROUTE_RESOLVER_H
