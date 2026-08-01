/**
 * @file WorkerTaskClient.h
 * @brief Master→Worker 具体 RPC 客户端
 *
 * 收敛原 WorkerClient、WorkerChannelPool 和 WorkerExecutionPort 为单一具体类。
 * 管理按 endpoint 缓存的直连 Channel，并提供 StartTask/CalculateTask/GetTask 远程调用。
 */

#ifndef DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>
#include <google/protobuf/struct.pb.h>

#include "Worker/WorkerService.h"
#include "worker_execution.pb.h"

namespace dcp {

// ==================== 调用命令与结果类型 ====================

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

// ==================== WorkerTaskClient 配置与实现 ====================

inline constexpr int kDefaultWorkerConnectTimeoutMs = 3000;
inline constexpr int kDefaultWorkerTimeoutMs = 120000;
inline constexpr int kDefaultWorkerMaxRetry = 3;
inline constexpr int kDefaultGetTaskTimeoutMs = 1000;

/** @brief WorkerTaskClient 配置选项 */
struct WorkerTaskClientOptions
{
    int connectTimeoutMs = kDefaultWorkerConnectTimeoutMs;
    int timeoutMs = kDefaultWorkerTimeoutMs;
    int maxRetry = kDefaultWorkerMaxRetry;
    int getTaskTimeoutMs = kDefaultGetTaskTimeoutMs;
};

/**
 * @brief Master→Worker 具体 RPC 客户端
 *
 * 管理按 endpoint 缓存的直连 Channel，提供 StartTask/CalculateTask/GetTask 远程调用。
 * 测试使用本地 fake Worker RPC 服务器验证，不设抽象接口。
 * Standalone 模式通过继承覆写三个调用方法实现进程内执行。
 */
class WorkerTaskClient
{
public:
    explicit WorkerTaskClient(const WorkerTaskClientOptions& options = WorkerTaskClientOptions());
    virtual ~WorkerTaskClient() = default;

    WorkerTaskClient(const WorkerTaskClient&) = delete;
    WorkerTaskClient& operator=(const WorkerTaskClient&) = delete;

    /** @brief 将异步任务发送到固定 Worker */
    virtual RouteJobDispatchResult StartTask(const StartTaskCommand& command);

    /** @brief 在固定 Worker 执行同步计算 */
    virtual RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command);

    /** @brief 从固定 Worker 查询任务快照 */
    virtual RefreshTaskResult GetTask(const GetTaskCommand& command);

private:
    /** @brief 获取或创建到指定 Worker endpoint 的直连 Channel */
    brpc::Channel* GetChannel(const std::string& endpoint);

    WorkerTaskClientOptions m_options;
    bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_endpointChannels;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H
