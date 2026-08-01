/**
 * @file StandaloneWorkerExecution.h
 * @brief Standalone 进程内 Worker 执行 Adapter
 */

#ifndef DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
#define DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H

#include "Worker/WorkerExecutionPort.h"

namespace dcp {

class TaskService;

/** @brief 将统一 Worker 执行接口映射到进程内 TaskService */
class StandaloneWorkerExecution final : public WorkerExecutionPort
{
public:
    /**
     * @brief 构造 Standalone Worker Adapter
     * @param taskService 必须比本 Adapter 长寿的进程内 TaskService
     */
    explicit StandaloneWorkerExecution(TaskService& taskService);

    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override;
    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override;
    RefreshTaskResult GetTask(const GetTaskCommand& command) override;

private:
    TaskService& m_taskService;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
