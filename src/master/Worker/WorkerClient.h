/**
 * @file WorkerClient.h
 * @brief Master 到 Worker v2 同步计算客户端
 */

#ifndef DCP_MASTER_WORKER_WORKER_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_CLIENT_H

#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>

#include "Job/JobTypes.h"

namespace dcp {

/** @brief Worker v2 客户端配置 */
struct WorkerClientOptions
{
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
};

/** @brief 封装 Master 到固定 Worker endpoint 的单次 v2 Calculate 调用 */
class WorkerClient
{
public:
    explicit WorkerClient(WorkerClientOptions options = {});

    WorkerClient(const WorkerClient&) = delete;
    WorkerClient& operator=(const WorkerClient&) = delete;

    /** @brief 执行一次同步计算；Controller 固定禁用自动重试 */
    CalculateResult Calculate(const WorkerDispatchTarget& target, const CalculateCommand& command);

    /** @brief 丢弃 endpoint 的复用 Channel（Worker 会话被逐出时调用；幂等） */
    void RemoveChannel(const std::string& endpoint);

private:
    /** @brief 获取或创建 endpoint 对应的复用 Channel */
    brpc::Channel* GetChannel(const std::string& endpoint);

    WorkerClientOptions m_options;
    bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_channels;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_CLIENT_H
