/**
 * @file JobTypes.h
 * @brief Master 进程内 Job 状态与事件类型（无 Proto 依赖）
 */

#ifndef DCP_MASTER_JOB_JOB_TYPES_H
#define DCP_MASTER_JOB_JOB_TYPES_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace dcp {

/** @brief Master 内部 Job 状态枚举 */
enum class JobState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

/** @brief Master 保存的外部 Job 状态投影 */
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    std::string workerEndpoint;
    std::string workerInstanceId;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::uint64_t acceptedEventRevision = 0;
    std::chrono::steady_clock::time_point updatedAt;
    std::optional<std::chrono::steady_clock::time_point> finishedAt;
};

/** @brief Worker 上报的 Job 状态事件（Proto 无关） */
struct WorkerJobEvent
{
    std::string endpoint;
    std::string workerInstanceId;
    std::string jobId;
    std::uint64_t revision = 0;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/** @brief Worker 刷新拉取的结果（Proto 无关） */
struct JobRefreshData
{
    bool fetched = false;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/** @brief Job 事件应用结果码 */
enum class JobEventCode
{
    kOk,
    kNotFound,
    kInvalidArgument,
    kAlreadyExists,
    kUnavailable,
    kInternalError,
};

/** @brief Worker JobEvent 应用结果 */
struct JobEventApplyResult
{
    JobEventCode code = JobEventCode::kInternalError;
    std::string message;
    std::uint64_t acceptedRevision = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_TYPES_H
