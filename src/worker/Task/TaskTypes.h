/**
 * @file TaskTypes.h
 * @brief Worker 同步计算内部类型
 */

#ifndef DCP_WORKER_TASK_TASK_TYPES_H
#define DCP_WORKER_TASK_TASK_TYPES_H

#include <cstddef>

namespace dcp {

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
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_TYPES_H
