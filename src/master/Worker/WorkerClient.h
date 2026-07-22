/**
 * @file WorkerClient.h
 * @brief 通过 brpc 调用远程 Worker 执行能力
 */

#ifndef DCP_MASTER_WORKER_WORKER_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_CLIENT_H

#include "Scheduler/WorkerChannelPool.h"
#include "WorkerExecutionPort.h"

namespace dcp {

inline constexpr int kDefaultGetTaskTimeoutMs = 1000;

/** @brief WorkerClient 专用配置 */
struct WorkerClientOptions
{
    int getTaskTimeoutMs = kDefaultGetTaskTimeoutMs;
};

/** @brief 远程 WorkerExecutionPort Adapter */
class WorkerClient final : public WorkerExecutionPort
{
public:
    /**
     * @brief 构造远程 Worker Adapter
     * @param channelPool 由组合根持有且必须比本对象长寿的 Channel 池
     * @param options GetTask 专用配置
     */
    WorkerClient(WorkerChannelPool& channelPool, const WorkerClientOptions& options = WorkerClientOptions());

    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override;
    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override;
    RefreshTaskResult GetTask(const GetTaskCommand& command) override;

private:
    WorkerChannelPool& m_channelPool;
    WorkerClientOptions m_options;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_CLIENT_H
