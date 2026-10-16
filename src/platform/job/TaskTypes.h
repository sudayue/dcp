/**
 * @file TaskTypes.h
 * @brief Worker 同步计算内部类型
 */

#ifndef DCP_PLATFORM_JOB_TASK_TYPES_H
#define DCP_PLATFORM_JOB_TASK_TYPES_H

#include <chrono>
#include <cstddef>

#include "contracts/ExecutionContract.h"
#include "node/NodeTypes.h"

namespace dcp {

/** @brief 根调用准备结果；不代表结果空间、任务树或执行槽位已经接纳。 */
struct PreparedRootCall
{
    execution_contract::ExecutionCall invocation;
    RootSelection selected;
    std::chrono::steady_clock::time_point deadline;
};

/** @brief 控制端同一同步边界采样的任务记录与真实信用。 */
struct TaskCoordinatorSnapshot
{
    std::size_t rootTrees = 0;
    std::size_t taskRecords = 0;
    std::size_t activeCalls = 0;
    std::size_t computeInvocations = 0;
    std::size_t awaitingExecutionExit = 0;
    std::size_t unknownExecutions = 0;
    std::size_t returnedExecutions = 0;
    std::size_t cancellingExecutions = 0;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_TASK_TYPES_H
