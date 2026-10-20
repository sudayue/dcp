/** @brief Job 生命周期、冻结执行条件和有限元数据；不存放业务结果字节。 */
#ifndef DCP_PLATFORM_JOB_JOB_TYPES_H
#define DCP_PLATFORM_JOB_JOB_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "node/NodeTypes.h"

namespace dcp {
using JobTimePoint = std::chrono::steady_clock::time_point;

/** @brief 根调用准备结果；拥有原始输入，尚未预留结果空间、任务树或执行槽位。 */
struct PreparedRootCall
{
    std::string requestId;
    std::string inputData;
    RootSelection selected;
    std::chrono::steady_clock::time_point deadline;

    PreparedRootCall() = default;
    PreparedRootCall(PreparedRootCall&&) noexcept = default;
    PreparedRootCall& operator=(PreparedRootCall&&) noexcept = default;
    PreparedRootCall(const PreparedRootCall&) = delete;
    PreparedRootCall& operator=(const PreparedRootCall&) = delete;
};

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
    PayloadEncoding encoding = PayloadEncoding::kUnspecified;
    std::size_t size = 0;  ///< 完整结果长度，单位字节。
    execution_contract::ExecutionReceipt receipt;
    JobTimePoint expiresAt;
};
struct JobRecord
{
    std::string jobId;
    std::string requestId;
    PluginSelection selection;
    PayloadEncoding expectedOutputEncoding;
    JobState state = JobState::kPending;
    JobTimePoint deadline;
    /// 接纳时冻结的完整结果上限，单位字节。
    std::size_t maxResultSize = 0;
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

#endif  // DCP_PLATFORM_JOB_JOB_TYPES_H
