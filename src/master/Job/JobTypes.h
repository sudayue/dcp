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

#include "common/Execution/ExecutionContract.h"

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

/**
 * @brief Master 保存的异步 Job 状态
 *
 * `state` 只描述排队/运行/终态，`executionCode` 描述执行结果，两者不得互相代替：
 * 终态必须保留机器可读的执行码，否则查询方只能解析自然语言文案，无法区分
 * “超时（执行是否完成未知）”与“内部错误”等语义不同的失败。
 */
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    /// 人类可读文案；可能已被截断，不得作为客户端分支依据
    std::string errorMessage;
    /**
     * @brief 终态执行码
     *
     * Pending / Running 恒为 `nullopt`，避免未完成作业携带伪终态结果；
     * 进入终态时提交一次且不再变更（重复完成被 `JobTable::CompleteJob` 拒绝）。
     */
    std::optional<execution_contract::ExecutionCode> executionCode;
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

/** @brief JobService 唯一执行端口 */
struct JobExecutionPort
{
    std::function<execution_contract::ExecutionOutcome(const WorkerDispatchTarget&,
                                                       const execution_contract::ExecutionCommand&)>
        calculate;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_TYPES_H
