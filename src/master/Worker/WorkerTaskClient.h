/**
 * @file WorkerTaskClient.h
 * @brief Master→Worker 具体 RPC 客户端
 *
 * 收敛原 WorkerClient、WorkerChannelPool 和 WorkerExecutionPort 为单一具体类。
 * 管理按 endpoint 缓存的直连 Channel，并提供 StartTask/CalculateTask/GetTask 远程调用。
 * 公开接口只使用内部类型，Proto 转换全部在本类实现内完成。
 */

#ifndef DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H

#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>

#include "Job/JobTypes.h"

namespace dcp {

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
 * Standalone 模式通过 JobExecutionPort 注入进程内执行适配器。
 */
class WorkerTaskClient
{
public:
    explicit WorkerTaskClient(const WorkerTaskClientOptions& options = WorkerTaskClientOptions());

    WorkerTaskClient(const WorkerTaskClient&) = delete;
    WorkerTaskClient& operator=(const WorkerTaskClient&) = delete;

    /** @brief 将异步任务发送到固定 Worker（单次 Controller 禁重试，传输未知返回 kIndeterminate） */
    StartTaskResult StartTask(const WorkerDispatchTarget& target, const StartTaskCommand& command);

    /** @brief 在固定 Worker 执行同步计算 */
    CalculateResult CalculateTask(const WorkerDispatchTarget& target, const CalculateCommand& command);

    /** @brief 从固定 Worker 查询任务快照 */
    QueryTaskResult GetTask(const WorkerDispatchTarget& target, const QueryTaskCommand& command);

private:
    /** @brief 获取或创建到指定 Worker endpoint 的直连 Channel */
    brpc::Channel* GetChannel(const std::string& endpoint);

    WorkerTaskClientOptions m_options;
    bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_endpointChannels;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_TASK_CLIENT_H
