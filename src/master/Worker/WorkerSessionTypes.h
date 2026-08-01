/**
 * @file WorkerSessionTypes.h
 * @brief Master 进程内 Worker 会话身份类型（无 Proto 依赖）
 *
 * 提供 WorkerSession、WorkerSessionHash、WorkerSessionSet 和 WorkerDispatchTarget，
 * 供 JobRegistry 和 WorkerService 共同使用，避免 JobRegistry 依赖 Proto 头文件。
 */

#ifndef DCP_MASTER_WORKER_WORKER_SESSION_TYPES_H
#define DCP_MASTER_WORKER_WORKER_SESSION_TYPES_H

#include <cstddef>
#include <functional>
#include <string>
#include <unordered_set>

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

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_SESSION_TYPES_H
