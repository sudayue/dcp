/**
 * @file WorkerTypes.h
 * @brief Master 进程内 Worker 会话与调度目标类型（无 Proto 依赖）
 */

#ifndef DCP_MASTER_WORKER_WORKER_TYPES_H
#define DCP_MASTER_WORKER_WORKER_TYPES_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace dcp {

/** @brief 由 endpoint 和不可复用 instanceId 共同标识的 Worker 会话 */
struct WorkerSession
{
    std::string endpoint;
    std::string instanceId;

    bool operator==(const WorkerSession& other) const
    {
        return endpoint == other.endpoint && instanceId == other.instanceId;
    }

    bool operator!=(const WorkerSession& other) const { return !(*this == other); }
};

/** @brief WorkerSession 哈希函数 */
struct WorkerSessionHash
{
    std::size_t operator()(const WorkerSession& session) const noexcept
    {
        const auto endpointHash = std::hash<std::string>{}(session.endpoint);
        const auto instanceIdHash = std::hash<std::string>{}(session.instanceId);
        return endpointHash ^ (instanceIdHash << 1U);
    }
};

using WorkerSessionSet = std::unordered_set<WorkerSession, WorkerSessionHash>;

/** @brief 一次 Worker 调用的固定目标 */
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
};

/** @brief 插件类型 */
enum class PluginKind
{
    kModel,
    kHost,
};

/** @brief 内部插件视图（Proto 无关，由 WorkerReportRpc 逐字段转换） */
struct PluginView
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::int64_t pluginId = 0;
    std::string contractDigest;
    PluginKind kind = PluginKind::kModel;
    std::vector<std::string> capabilities;
    std::string modelInfoJson;
    std::string routeKey;

    bool operator==(const PluginView& other) const
    {
        return instanceId == other.instanceId && rpcEndpoint == other.rpcEndpoint && processId == other.processId &&
               pluginId == other.pluginId && contractDigest == other.contractDigest && kind == other.kind &&
               capabilities == other.capabilities && modelInfoJson == other.modelInfoJson && routeKey == other.routeKey;
    }

    bool operator!=(const PluginView& other) const { return !(*this == other); }
};

/** @brief Master→Worker 调用归一化状态（唯一内部失败分类） */
enum class WorkerCallStatus
{
    kOk,
    kAlreadyExists,
    kNotFound,
    kInvalidArgument,
    kCapacityExhausted,
    kRejected,
    kUnavailable,
    kTransportFailure,
    kInstanceMismatch,
    kIndeterminate,
    kInternal,
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_TYPES_H
