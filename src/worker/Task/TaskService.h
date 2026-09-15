/**
 * @file TaskService.h
 * @brief Worker 同步计算与本地容量门禁
 */

#ifndef DCP_WORKER_TASK_TASK_SERVICE_H
#define DCP_WORKER_TASK_TASK_SERVICE_H

#include <memory>

#include "common/Execution/ExecutionContract.h"

#include "Plugin/PluginService.h"
#include "TaskTypes.h"

namespace dcp {

/** @brief 以 RAII permit 约束 Worker 同步 Calculate 并发 */
class TaskService
{
public:
    TaskService(TaskServiceOptions options, PluginService& plugins);
    ~TaskService();

    TaskService(const TaskService&) = delete;
    TaskService& operator=(const TaskService&) = delete;

    bool Start();
    void Stop();
    execution_contract::ExecutionOutcome Calculate(const execution_contract::ExecutionCommand& command);
    TaskServiceState GetState() const;
    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_SERVICE_H
