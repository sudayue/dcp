/**
 * @file TaskTypes.h
 * @brief Worker 同步计算内部类型
 */

#ifndef DCP_WORKER_TASK_TASK_TYPES_H
#define DCP_WORKER_TASK_TASK_TYPES_H

#include <cstddef>
#include <string>

namespace dcp {

enum class TaskServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

enum class ResultCode
{
    kOk,
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kInternalError,
};

struct ResultStatus
{
    ResultCode code = ResultCode::kInternalError;
    std::string message;
};

struct TaskCalculateCommand
{
    std::string routeKey;
    std::string payloadJson;
};

struct TaskCalculateResult
{
    ResultStatus status;
    std::string resultJson;
};

struct TaskServiceOptions
{
    std::size_t maxTasks = 4;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_TYPES_H
