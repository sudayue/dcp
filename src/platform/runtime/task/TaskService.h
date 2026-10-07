/**
 * @file TaskService.h
 * @brief Worker 异步计算与本地容量门禁
 */

#ifndef DCP_PLATFORM_RUNTIME_TASK__TASK_SERVICE_H
#define DCP_PLATFORM_RUNTIME_TASK__TASK_SERVICE_H

#include <memory>

#include "common/Execution/ExecutionContract.h"
#include "core/task/TaskTypes.h"
#include "runtime/execution/PluginService.h"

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
    /** @brief 执行业务字节，不解释 JSON；deadline 为本跳到达时建立的单调时钟期限。 */
    void ExecuteAsync(
        execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
        execution_contract::ExecutionDone done
    );
    TaskServiceState GetState() const;
    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_TASK__TASK_SERVICE_H
