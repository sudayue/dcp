/**
 * @file StandaloneWorkerExecution.h
 * @brief Standalone 进程内 Worker 执行 Adapter
 */

#ifndef DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
#define DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H

#include "Worker/WorkerExecutionPort.h"

namespace dcp {

class TaskExecutor;

/** @brief 将统一 Worker 执行接口映射到进程内 TaskExecutor */
class StandaloneWorkerExecution final : public WorkerExecutionPort
{
public:
    /**
     * @brief 构造 Standalone Worker Adapter
     * @param taskExecutor 必须比本 Adapter 长寿的进程内 TaskExecutor
     */
    explicit StandaloneWorkerExecution(TaskExecutor& taskExecutor);

    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override;
    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override;
    RefreshTaskResult GetTask(const GetTaskCommand& command) override;

private:
    TaskExecutor& m_taskExecutor;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
