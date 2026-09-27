/**
 * @file TaskService.h
 * @brief Worker 异步计算与本地容量门禁
 */

#ifndef DCP_WORKER_TASK_TASK_SERVICE_H
#define DCP_WORKER_TASK_TASK_SERVICE_H

#include <memory>

#include "common/Execution/ExecutionContract.h"
#include "Plugin/PluginService.h"
#include "TaskTypes.h"

namespace dcp {

/** @brief 以 RAII permit 约束 Worker 异步 Calculate 在途请求 */
class TaskService
{
public:
    TaskService(TaskServiceOptions options, PluginService& plugins);
    ~TaskService();

    TaskService(const TaskService&) = delete;
    TaskService& operator=(const TaskService&) = delete;

    bool Start();
    /** @brief 关闭计算接纳，不等待已接纳计算 */
    void Close();
    void Stop();
    /** @brief Permit 覆盖发起、完成通知及清理尾部；允许内联完成 */
    void CalculateAsync(execution_contract::ExecutionCommand command, execution_contract::ExecutionDone done);
    TaskServiceState GetState() const;
    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_SERVICE_H
