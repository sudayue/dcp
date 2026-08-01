/**
 * @file WorkerTypes.h
 * @brief Master 进程内 Worker 管理类型
 */

#ifndef DCP_MASTER_WORKER_WORKER_TYPES_H
#define DCP_MASTER_WORKER_WORKER_TYPES_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dcp::master {

enum class PluginKind
{
    kModel,
    kHost,
};

enum class WorkerState
{
    kOnline,
    kOffline,
};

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

struct WorkerRegistration
{
    WorkerSession session;
};

struct PluginView
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct WorkerSnapshot
{
    WorkerSession session;
    std::uint64_t revision = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
};

struct WorkerView
{
    WorkerSession session;
    WorkerState state = WorkerState::kOnline;
    std::uint64_t revision = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
};

enum class WorkerSelectStatus
{
    kReady,
    kRouteNotFound,
    kCapacityExhausted,
};

struct WorkerSelectResult
{
    WorkerSelectStatus status = WorkerSelectStatus::kRouteNotFound;
    std::optional<WorkerSession> worker;
};

enum class WorkerCallError
{
    kNone,
    kInvalidArgument,
    kUnavailable,
    kInstanceMismatch,
    kCapacityExhausted,
    kTimeout,
    kIndeterminate,
    kInternal,
};

struct CalculateCommand
{
    std::string routeKey;
    std::string payloadJson;
};

struct CalculateResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    std::string resultJson;
    std::string message;
};

struct StartTaskCommand
{
    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

struct StartTaskResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    std::string message;
};

struct QueryTaskCommand
{
    std::string jobId;
};

enum class TaskState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

struct QueryTaskResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    TaskState state = TaskState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::string message;
};

inline std::string MakeRouteKey(PluginKind kind, std::int64_t pluginId)
{
    const char* prefix = kind == PluginKind::kModel ? "model/" : "host/";
    return std::string(prefix) + std::to_string(pluginId);
}

inline std::vector<std::string> RoutesOf(const PluginView& plugin)
{
    return {MakeRouteKey(plugin.kind, plugin.pluginId)};
}

}  // namespace dcp::master

#endif  // DCP_MASTER_WORKER_WORKER_TYPES_H
