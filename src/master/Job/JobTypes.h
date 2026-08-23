/**
 * @file JobTypes.h
 * @brief Master 进程内 Job 状态与执行端口类型
 */

#ifndef DCP_MASTER_JOB_JOB_TYPES_H
#define DCP_MASTER_JOB_JOB_TYPES_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "Worker/WorkerTypes.h"

namespace dcp {

/** @brief Master 内部 Job 状态枚举 */
enum class JobState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

/** @brief Master 保存的异步 Job 状态 */
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::chrono::steady_clock::time_point updatedAt;
    std::optional<std::chrono::steady_clock::time_point> finishedAt;
};

/** @brief 异步 Job 受理结果码 */
enum class JobStartCode
{
    kOk,
    kInvalidArgument,
    kUnavailable,
    kInternalError,
};

/** @brief 同步计算命令 */
struct CalculateCommand
{
    std::string routeKey;
    std::string payloadJson;
};

/** @brief 同步计算结果 */
struct CalculateResult
{
    WorkerCallStatus status = WorkerCallStatus::kInternal;
    std::string resultJson;
    std::string message;
};

/** @brief JobService 唯一执行端口 */
struct JobExecutionPort
{
    std::function<CalculateResult(const WorkerDispatchTarget&, const CalculateCommand&)> calculate;
    /// 传输失败逐出 Worker 会话后丢弃对应复用 Channel（可空；由装配层绑定客户端清理）
    std::function<void(const std::string& endpoint)> invalidateChannel;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_TYPES_H
