/**
 * @file TaskTypes.h
 * @brief Worker Task 内部命令与结果类型（proto-free）
 *
 * TaskService（Worker Proto 适配层）与 TaskExecutor/TaskCoordinator 之间的内部契约。
 * 协议层 dcp::v1::* 只在 TaskService 边界出现，Task 核心不依赖 protobuf。
 */

#ifndef DCP_WORKER_TASK_TASK_TYPES_H
#define DCP_WORKER_TASK_TASK_TYPES_H

#include <cstdint>
#include <string>

#include "ExecutionTypes.h"

namespace dcp {

/**
 * @brief Worker 执行入口返回给协议适配层的类型化失败原因
 */
enum class WorkerExecutionFailureReason
{
    kNone,
    kCapacityExhausted,
    kRejected,
    kInternal,
};

/**
 * @brief 异步任务启动命令
 */
struct TaskStartCommand
{
    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

/**
 * @brief 异步任务启动结果
 */
struct TaskStartResult
{
    ResultStatus status;
    WorkerExecutionFailureReason failureReason = WorkerExecutionFailureReason::kRejected;
};

/**
 * @brief 异步任务查询命令
 */
struct TaskQuery
{
    std::string jobId;
};

/**
 * @brief 异步任务查询结果
 */
struct TaskQueryResult
{
    ResultStatus status;
    std::string jobId;
    TaskExecutionState state = TaskExecutionState::kUnspecified;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/**
 * @brief 同步计算命令
 */
struct TaskCalculateCommand
{
    std::string routeKey;
    std::string payloadJson;
};

/**
 * @brief 同步计算结果
 */
struct TaskCalculateResult
{
    ResultStatus status;
    WorkerExecutionFailureReason failureReason = WorkerExecutionFailureReason::kRejected;
    std::string resultJson;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_TYPES_H
