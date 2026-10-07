/** @brief Worker 目录的外围时钟、清理与移除通知配置 */
#ifndef DCP_PLATFORM_RUNTIME_NODE__WORKER_OPTIONS_H
#define DCP_PLATFORM_RUNTIME_NODE__WORKER_OPTIONS_H
#include <chrono>
#include <functional>

#include "core/node/WorkerTypes.h"

namespace dcp {
using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
using WorkerServiceClockNow = std::function<WorkerServiceTimePoint()>;
struct WorkerServiceOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::chrono::milliseconds expirySweepInterval{1000};
    WorkerServiceClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
    /**
     * @brief 会话移除通知（心跳过期、实例替换、显式失效三条路径统一触发）
     *
     * 参数携带**被移除实例**的准确 endpoint + instanceId，由装配层绑定客户端缓存清理，
     * 使目录与 Channel 缓存收敛。回调在目录锁外执行，目录核心不因此依赖 RPC Client；
     * 按 (endpoint, instanceId) 精确匹配，旧实例的迟到事件不会误删新实例。
     */
    std::function<void(const WorkerSession&)> sessionRemovedCallback;
};
}  // namespace dcp
#endif
