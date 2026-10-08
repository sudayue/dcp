/** @brief Job 生命周期、冻结执行条件和有限元数据；不存放业务结果字节。 */
#ifndef DCP_PLATFORM_CORE_JOB_JOB_TYPES_H
#define DCP_PLATFORM_CORE_JOB_JOB_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "common/Execution/ExecutionContract.h"
#include "common/Execution/ExecutionState.h"
#include "core/node/WorkerTypes.h"
#include "core/task/TaskTypes.h"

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
/** @brief 运行时只派发一次；deadline 属于本地稳态时钟，完成通知允许同步执行。 */
struct JobExecutionPort
{
    std::function<void(
        WorkerDispatchTarget, execution_contract::ExecutionInvocation, JobTimePoint, execution_contract::ExecutionDone
    )>
        execute;
    /** @brief 正式控制链在根接纳时建立任务树；缺失只用于独立 Job 消费者测试。 */
    std::function<std::optional<execution_contract::ExecutionOutcome>(
        const std::string&, execution_contract::ExecutionInvocation&, JobTimePoint
    )>
        admitRoot{};
    std::function<void(const std::string&)> finishRoot{};
    std::function<void(const std::string&, execution_contract::ExecutionCode)> cancelRoot{};
    std::function<TaskCoordinatorSnapshot()> taskSnapshot{};
    std::function<data::DataStatistics()> dataSnapshot{};
    std::function<std::optional<execution_contract::ExecutionProgress>(const std::string&)> rootProgress{};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_CORE_JOB_JOB_TYPES_H
