/**
 * @file WorkerExecutionPort.h
 * @brief Master 调用 Worker 执行能力的统一接口
 */

#ifndef DCP_MASTER_WORKER_WORKER_EXECUTION_PORT_H
#define DCP_MASTER_WORKER_WORKER_EXECUTION_PORT_H

#include <cstdint>
#include <string>

#include <google/protobuf/struct.pb.h>

#include "worker_execution.pb.h"

namespace dcp {

/** @brief 一次 Worker 调用的固定目标 */
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
};

/** @brief 异步任务分发命令 */
struct StartTaskCommand
{
    WorkerDispatchTarget target;
    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

/** @brief 同步计算命令 */
struct CalculateTaskCommand
{
    WorkerDispatchTarget target;
    std::string routeKey;
    std::string payloadJson;
};

/** @brief 固定 Worker 任务查询命令 */
struct GetTaskCommand
{
    WorkerDispatchTarget target;
    std::string jobId;
};

/** @brief Master 侧归一化的 Worker 调用失败原因 */
enum class WorkerCallFailureReason
{
    kNone,
    kInstanceMismatch,
    kCapacityExhausted,
    kWorkerRejected,
    kTransportFailure,
    kUnavailable,
    kInternal,
};

/**
 * @brief 将协议失败原因映射为 Master 本地域值
 * @param reason Worker 协议返回的结构化原因
 * @param code RPC 业务状态码
 * @return Master 本地失败原因
 */
inline WorkerCallFailureReason MapWorkerCallFailureReason(dcp::v1::WorkerFailureReason reason,
                                                          dcp::v1::OperationCode code)
{
    if (code == dcp::v1::OPERATION_CODE_OK) {
        return WorkerCallFailureReason::kNone;
    }
    switch (reason) {
        case dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH:
            return WorkerCallFailureReason::kInstanceMismatch;
        case dcp::v1::WORKER_FAILURE_REASON_CAPACITY_EXHAUSTED:
            return WorkerCallFailureReason::kCapacityExhausted;
        case dcp::v1::WORKER_FAILURE_REASON_REJECTED:
            return WorkerCallFailureReason::kWorkerRejected;
        case dcp::v1::WORKER_FAILURE_REASON_INTERNAL:
            return WorkerCallFailureReason::kInternal;
        case dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED:
        default:
            return WorkerCallFailureReason::kUnavailable;
    }
}

/** @brief 异步任务分发结果 */
struct RouteJobDispatchResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    std::string message;
    WorkerCallFailureReason failureReason = WorkerCallFailureReason::kUnavailable;
};

/** @brief 同步计算分发结果 */
struct RouteCalculationDispatchResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    std::string message;
    google::protobuf::Struct result;
    WorkerCallFailureReason failureReason = WorkerCallFailureReason::kUnavailable;
};

/**
 * @brief 从绑定 Worker 拉取的任务快照
 *
 * fetched=false 表示未取得有效快照；code/message 区分远端业务失败与普通无快照，
 * 调用方仅在没有明确失败时保留当前 Job 投影。
 */
struct RefreshTaskResult
{
    bool fetched = false;
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_UNSPECIFIED;
    std::string message;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_UNSPECIFIED;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    WorkerCallFailureReason failureReason = WorkerCallFailureReason::kUnavailable;
};

/** @brief 隔离远程 RPC 和 Standalone 进程内执行的 Worker 调用接口 */
class WorkerExecutionPort
{
public:
    virtual ~WorkerExecutionPort() = default;

    /** @brief 将异步任务发送到固定 Worker */
    virtual RouteJobDispatchResult StartTask(const StartTaskCommand& command) = 0;

    /** @brief 在固定 Worker 执行同步计算 */
    virtual RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) = 0;

    /** @brief 从固定 Worker 查询任务快照 */
    virtual RefreshTaskResult GetTask(const GetTaskCommand& command) = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_EXECUTION_PORT_H
