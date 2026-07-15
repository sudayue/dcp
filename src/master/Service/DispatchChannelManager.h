/**
 * @file DispatchChannelManager.h
 * @brief 作业分发 Channel 管理器
 *
 * 管理按 endpoint 缓存的直连 Channel；保留 workers.list Channel 作为迁移期兼容入口。
 */

#ifndef DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
#define DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H

#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>

#include "Config/AppConfig.h"

namespace dcp {

/// Channel 连接配置选项
struct DispatchChannelOptions
{
    int connectTimeoutMs = kDefaultConnectTimeoutMs;
    int timeoutMs = kDefaultChannelTimeoutMs;
    int maxRetry = kDefaultChannelMaxRetry;

    DispatchChannelOptions() = default;
    DispatchChannelOptions(int ct, int t, int mr) : connectTimeoutMs(ct), timeoutMs(t), maxRetry(mr) {}
};

/**
 * @brief 作业分发 Channel 管理器
 *
 * 管理基于 workers.list 命名服务的 dispatch Channel。
 */
class DispatchChannelManager
{
public:
    explicit DispatchChannelManager(const DispatchChannelOptions& channelOpts);

    ~DispatchChannelManager() = default;

    DispatchChannelManager(const DispatchChannelManager&) = delete;
    DispatchChannelManager& operator=(const DispatchChannelManager&) = delete;

    /// 初始化默认 dispatch Channel（基于 workers.list 文件命名服务）
    bool InitDefaultChannel(const std::string& workerFile, const std::string& loadBalancer = "rr");

    /**
     * @brief 获取分发 Channel
     *
     * 返回迁移期基于 workers.list 的默认 Channel；新调度路径应调用 GetChannel(endpoint)。
     * @return 默认 dispatch Channel，未初始化时返回 nullptr
     */
    brpc::Channel* GetChannel();

    /** @brief 获取或创建到指定 Worker endpoint 的直连 Channel */
    brpc::Channel* GetChannel(const std::string& endpoint);

private:
    DispatchChannelOptions m_channelOpts;
    std::unique_ptr<brpc::Channel> m_defaultChannel;
    bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_endpointChannels;
};

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
