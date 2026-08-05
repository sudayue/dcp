/**
 * @file TaskTypes.h
 * @brief Worker Task 内部命令、结果与共享类型（proto-free）
 *
 * TaskService（统一 Task 业务服务）与 TaskRpc（Proto 适配层）之间的内部契约。
 * 协议层 dcp::v1::* 只在 TaskRpc 边界出现，Task 核心不依赖 protobuf。
 *
 * 本文件同时承载原 ExecutionTypes.h 的执行状态与结果码枚举，
 * 供 Task 与 Plugin 子系统共用。
 */

#ifndef DCP_WORKER_TASK_TASK_TYPES_H
#define DCP_WORKER_TASK_TASK_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace dcp {

// ---------------------------------------------------------------------------
// 执行状态与结果码（原 ExecutionTypes.h）
// ---------------------------------------------------------------------------

/**
 * @brief Worker 内部执行状态
 *
 * 取代协议层 dcp::v1::JobState 与 dcp::plugin::v1::ExecutionState 在内部类型中的使用。
 */
enum class TaskExecutionState
{
    kUnspecified,
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

/**
 * @brief TaskService 生命周期状态
 */
enum class TaskServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

/**
 * @brief 内部操作结果码，与 dcp::v1::OperationCode 一一对应
 */
enum class ResultCode
{
    kOk,
    kInvalidArgument,
    kNotFound,
    kAlreadyExists,
    kUnavailable,
    kTimeout,
    kInternalError,
    kNotSupported,
};

/**
 * @brief 内部操作状态（结果码 + 消息）
 */
struct ResultStatus
{
    ResultCode code = ResultCode::kInternalError;
    std::string message;
};

// ---------------------------------------------------------------------------
// 负载快照
// ---------------------------------------------------------------------------

/**
 * @brief Worker 共享执行负载快照
 */
struct LoadSnapshot
{
    std::size_t activeTasks = 0;
    std::size_t maxTasks = 0;
    std::uint64_t sourceGeneration = 0;
};

// ---------------------------------------------------------------------------
// 任务事件
// ---------------------------------------------------------------------------

/**
 * @brief Worker 向 Master 上报的任务状态事件
 */
struct WorkerTaskEvent
{
    std::string jobId;
    TaskExecutionState state = TaskExecutionState::kUnspecified;
    std::uint32_t progressPercent = 0;
    std::string result;
    std::string errorMessage;
    std::uint64_t eventRevision = 0;
};

// ---------------------------------------------------------------------------
// 失败原因
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// 命令与结果
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// TaskService 配置
// ---------------------------------------------------------------------------

/**
 * @brief 统一 TaskService 配置选项
 */
struct TaskServiceOptions
{
    std::size_t maxTasks = 4;                             ///< Worker 共享 Task 容量
    std::chrono::milliseconds pollInterval{200};          ///< 后台轮询间隔
    std::size_t maxConcurrentPolls = 4;                   ///< 固定状态查询并发窗口
    std::size_t maxPollsPerCycle = 256;                   ///< 单轮最大查询任务数
    std::uint32_t queryFailureThreshold = 2;              ///< 连续查询失败阈值
    // 仅限制终态结果正文；job_id、首次请求指纹和最小终态用于幂等，保留到 TaskService 停止。
    std::chrono::milliseconds resultRetention{600000};    ///< 终态结果正文保留时间
    std::size_t maxRetainedResults = 1000;                ///< 保留结果正文的任务数量上限
    std::size_t maxResultBytesPerTask = 1024 * 1024;      ///< 单任务结果字节上限
    std::size_t maxTotalResultBytes = 16 * 1024 * 1024;   ///< 全部保留结果字节预算
    std::size_t cleanupBatchSize = 64;                    ///< 单次最多清理的终态任务数
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_TYPES_H
