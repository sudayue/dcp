/**
 * @file StandaloneWorkerExecution.h
 * @brief Standalone 进程内 Worker 执行 Adapter
 */

#ifndef DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
#define DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H

#include "Worker/WorkerExecutionPort.h"

namespace dcp {

class WorkerComponent;

/** @brief 将统一 Worker 执行接口映射到进程内 WorkerComponent */
class StandaloneWorkerExecution final : public WorkerExecutionPort
{
public:
    /**
     * @brief 构造 Standalone Worker Adapter
     * @param workerComponent 必须比本 Adapter 长寿的进程内 WorkerComponent
     */
    explicit StandaloneWorkerExecution(WorkerComponent& workerComponent);

    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override;
    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override;
    RefreshTaskResult GetTask(const GetTaskCommand& command) override;

private:
    WorkerComponent& m_workerComponent;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_WORKER_EXECUTION_H
