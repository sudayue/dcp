/**
 * @file TaskTypes.h
 * @brief Worker 同步计算内部类型
 */

#ifndef DCP_PLATFORM_CORE_TASK_TASK_TYPES_H
#define DCP_PLATFORM_CORE_TASK_TASK_TYPES_H

#include <chrono>
#include <cstddef>

namespace dcp {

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

enum class TaskServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

struct TaskServiceOptions
{
    std::size_t maxTasks = 4;
    std::size_t maxComputeTasks = 4;
    std::size_t maxScopeRecords = 65536;
    std::chrono::milliseconds shutdownTimeout{5000};
};

}  // namespace dcp

#endif  // DCP_PLATFORM_CORE_TASK_TASK_TYPES_H
