/**
 * @file WorkerChannelPool.h
 * @brief 作业分发 Channel 管理器
 *
 * 管理按 endpoint 缓存的直连 Channel。
 */

#ifndef DCP_MASTER_SCHEDULER_WORKER_CHANNEL_POOL_H
#define DCP_MASTER_SCHEDULER_WORKER_CHANNEL_POOL_H

#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>

namespace dcp {

inline constexpr int kDefaultWorkerChannelConnectTimeoutMs = 3000;
inline constexpr int kDefaultWorkerChannelTimeoutMs = 120000;
inline constexpr int kDefaultWorkerChannelMaxRetry = 3;

/// Channel 连接配置选项
struct WorkerChannelOptions
{
    int connectTimeoutMs = kDefaultWorkerChannelConnectTimeoutMs;
    int timeoutMs = kDefaultWorkerChannelTimeoutMs;
    int maxRetry = kDefaultWorkerChannelMaxRetry;

    WorkerChannelOptions() = default;
    WorkerChannelOptions(int ct, int t, int mr) : connectTimeoutMs(ct), timeoutMs(t), maxRetry(mr) {}
};

/**
 * @brief 作业分发 Channel 管理器
 *
 * 隐藏 brpc Channel 的创建参数与并发缓存细节。
 */
class WorkerChannelPool
{
public:
    explicit WorkerChannelPool(const WorkerChannelOptions& channelOpts);

    ~WorkerChannelPool() = default;

    WorkerChannelPool(const WorkerChannelPool&) = delete;
    WorkerChannelPool& operator=(const WorkerChannelPool&) = delete;

    /** @brief 获取或创建到指定 Worker endpoint 的直连 Channel */
    brpc::Channel* GetChannel(const std::string& endpoint);

private:
    WorkerChannelOptions m_channelOpts;
    bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_endpointChannels;
};

}  // namespace dcp

#endif  // DCP_MASTER_SCHEDULER_WORKER_CHANNEL_POOL_H
