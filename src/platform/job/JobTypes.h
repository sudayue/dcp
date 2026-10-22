/** @brief Job 生命周期、冻结执行条件和有限元数据；不存放业务结果字节。 */
#ifndef DCP_PLATFORM_JOB_JOB_TYPES_H
#define DCP_PLATFORM_JOB_JOB_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "contracts/ExecutionOutcome.h"
#include "node/NodeTypes.h"

namespace dcp {
using JobTimePoint = std::chrono::steady_clock::time_point;
using JobUtcTimePoint = std::chrono::system_clock::time_point;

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
    JobUtcTimePoint expiresAtUtc;  ///< 存储提交固定的绝对到期时间；读取与清理的唯一权威。
};
struct JobResultExpiry
{
    JobTimePoint observedExpiry;  ///< 仅供进程内展示的单调时钟投影，不决定文件留存。
    JobUtcTimePoint expiresAtUtc;
};
/** @brief 完整失败结论；执行事实与失败原因属于同一分支，不携带成功结果。 */
struct JobFailure
{
    execution_contract::ExecutionFailure execution;
    std::string message;
    JobFailureStage stage = JobFailureStage::kExecution;
};

/** @brief 已完成发布的候选；成功摘要与失败互斥，成功期限由存储提交结果另行交付。 */
using JobCompletion = std::variant<TaskDelivered, JobFailure>;

/** @brief 有限 Job 观察值；阶段由唯一互斥分支维护，不拥有正文或执行资源。 */
class JobRecord
{
public:
    std::string jobId;
    std::string requestId;
    PluginSelection selection;
    PayloadEncoding expectedOutputEncoding = PayloadEncoding::kUnspecified;
    JobTimePoint deadline;
    /// 接纳时冻结的完整结果上限，单位字节。
    std::size_t maxResultSize = 0;
    std::string resultToken;  ///< 接纳时固定的结果预留身份，旧完成不能写入随后同名对象。

    /** @brief 从阶段及完整终态推导展示状态；不保存另一份成功或失败标志。 */
    JobState State() const noexcept
    {
        if (std::holds_alternative<Pending>(m_phase)) {
            return JobState::kPending;
        }
        if (std::holds_alternative<Running>(m_phase)) {
            return JobState::kRunning;
        }
        if (std::holds_alternative<Publishing>(m_phase)) {
            return JobState::kPublishing;
        }
        if (std::holds_alternative<Succeeded>(m_phase)) {
            return JobState::kSucceeded;
        }
        const auto& failure = std::get<JobFailure>(m_phase);
        if (failure.execution.code == execution_contract::ExecutionCode::kTimeout) {
            return JobState::kTimedOut;
        }
        if (failure.execution.code == execution_contract::ExecutionCode::kCancelled) {
            return JobState::kCancelled;
        }
        return JobState::kFailed;
    }
    /** @brief 成功必有完整元数据，过期只改变读取可用性；其他阶段正常缺失。 */
    const JobResultMetadata* Result() const noexcept
    {
        const auto* success = std::get_if<Succeeded>(&m_phase);
        return success ? &success->result : nullptr;
    }
    const JobFailure* Failure() const noexcept { return std::get_if<JobFailure>(&m_phase); }
    bool ResultExpired() const noexcept
    {
        const auto* success = std::get_if<Succeeded>(&m_phase);
        return success && success->availability == ResultAvailability::kExpired;
    }
    bool ExecutionMayContinue() const noexcept
    {
        const auto* failure = Failure();
        return failure && failure->execution.fact == execution_contract::ExecutionFact::kMayContinue;
    }

private:
    friend class JobTable;
    struct Pending
    {
    };
    struct Running
    {
    };
    /** @brief 完成权领取时登记的无正文证据；期限清扫不再从 Publishing 名称反推执行事实。 */
    struct Publishing
    {
        TaskReport evidence;
    };
    enum class ResultAvailability
    {
        kAvailable,
        kExpired
    };
    struct Succeeded
    {
        JobResultMetadata result;
        ResultAvailability availability = ResultAvailability::kAvailable;
    };
    std::variant<Pending, Running, Publishing, Succeeded, JobFailure> m_phase{Pending{}};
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
