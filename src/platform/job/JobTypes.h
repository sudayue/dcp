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
    kSucceeded,
    kFailed,
    kTimedOut,
    kCancelled
};
struct JobResultMetadata
{
    PayloadEncoding encoding = PayloadEncoding::kUnspecified;
    std::size_t size = 0;  ///< 完整结果长度，单位字节。
    execution_contract::ExecutionReceipt receipt;
};
/** @brief 完整失败结论；执行事实与失败原因属于同一分支，不携带成功结果。 */
struct JobFailure
{
    execution_contract::ExecutionFailure execution;
    std::string message;
};

/** @brief 已完整接收并校验的候选结论；成功摘要与失败互斥，不包含结果存放位置。 */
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
    std::string resultToken;  ///< 接纳代次身份，旧完成不能写入随后同名对象。

    /** @brief 从阶段及完整终态推导展示状态；不保存另一份成功或失败标志。 */
    JobState State() const noexcept
    {
        if (std::holds_alternative<Pending>(m_phase)) {
            return JobState::kPending;
        }
        if (std::holds_alternative<Running>(m_phase)) {
            return JobState::kRunning;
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
    /** @brief 成功必有完整元数据；正文及其预算由外部持有，其他阶段正常缺失。 */
    const JobResultMetadata* Result() const noexcept
    {
        const auto* success = std::get_if<Succeeded>(&m_phase);
        return success ? &success->result : nullptr;
    }
    const JobFailure* Failure() const noexcept { return std::get_if<JobFailure>(&m_phase); }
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
    struct Succeeded
    {
        JobResultMetadata result;
    };
    std::variant<Pending, Running, Succeeded, JobFailure> m_phase{Pending{}};
};
enum class JobStartCode
{
    kOk,
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kInternalError
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_TYPES_H
