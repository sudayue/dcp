/** @brief 任务协调器的单次执行端口；装配层提供本地调用或远程传输。 */
#ifndef DCP_PLATFORM_RUNTIME_TASK_TASK_EXECUTION_PORT_H
#define DCP_PLATFORM_RUNTIME_TASK_TASK_EXECUTION_PORT_H

#include <chrono>
#include <functional>

#include "common/Execution/ExecutionContract.h"
#include "core/node/WorkerTypes.h"

namespace dcp {
using TaskTimePoint = std::chrono::steady_clock::time_point;

/** @brief 完成可内联；端口及其借用目标必须覆盖任务协调器的实际排空。 */
struct TaskExecutionPort
{
    std::function<void(
        WorkerDispatchTarget, execution_contract::ExecutionInvocation, TaskTimePoint, execution_contract::ExecutionDone
    )>
        execute;
};
}  // namespace dcp

#endif
