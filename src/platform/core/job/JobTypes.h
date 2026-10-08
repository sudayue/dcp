/** @brief Job 生命周期、冻结执行条件和有限元数据；不存放业务结果字节。 */
#ifndef DCP_PLATFORM_CORE_JOB_JOB_TYPES_H
#define DCP_PLATFORM_CORE_JOB_JOB_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "common/Execution/ExecutionContract.h"
#include "common/Execution/ExecutionState.h"

namespace dcp {
using JobTimePoint = std::chrono::steady_clock::time_point;
using JobWallTimePoint = std::chrono::system_clock::time_point;

enum class JobState
{
    kPending,
    kRunning,
    kPublishing,
    kSucceeded,
    kFailed,
    kTimedOut,
    kCancelled
};
enum class JobFailureStage
{
    kNone,
    kExecution,
    kDeadline,
    kStorage,
    kShutdown,
    kCancellation
};
struct JobResultMetadata
{
    PayloadSchema schema;
    std::size_t bytes = 0;
    execution_contract::ExecutionReceipt receipt;
    JobTimePoint expiresAt;
    JobWallTimePoint expiresAtWall;
};
struct JobRecord
{
    std::string jobId;
    std::string requestId;
    PluginSelection selection;
    PayloadSchema expectedOutput;
    JobState state = JobState::kPending;
    JobTimePoint deadline;
    std::size_t maxResultBytes = 0;
    std::chrono::milliseconds resultRetention{0};
    JobWallTimePoint createdAt;
    JobWallTimePoint updatedAt;
    std::optional<JobWallTimePoint> finishedAt;
    std::optional<JobResultMetadata> result;
    bool resultExpired = false;
    std::optional<execution_contract::ExecutionCode> executionCode;
    JobFailureStage failureStage = JobFailureStage::kNone;
    std::string errorMessage;
    std::string diagnostics;
    std::optional<int> externalCode;
    bool executionMayContinue = false;
    execution_contract::ExecutionProgress progress{"Accepted", 0, 0};
};
enum class JobStartCode
{
    kOk,
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kStorageError,
    kInternalError
};
}  // namespace dcp

#endif  // DCP_PLATFORM_CORE_JOB_JOB_TYPES_H
