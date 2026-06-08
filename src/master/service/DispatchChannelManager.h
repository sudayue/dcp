/**
 * @file DispatchChannelManager.h
 * @brief 作业分发 Channel 管理器
 *
 * 管理默认 dispatch Channel，基于 workers.list 命名服务。
 * 所有 Worker 均支持全量算法，无需维护算法专用 Channel。
 */

#ifndef DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
#define DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H

#include <memory>
#include <string>

#include <brpc/channel.h>

#include "config/AppConfig.h"

namespace dcp {

/// Channel 连接配置选项
struct DispatchChannelOptions {
    int connectTimeoutMs = kDefaultConnectTimeoutMs;
    int timeoutMs = kDefaultChannelTimeoutMs;
    int maxRetry = kDefaultChannelMaxRetry;

    DispatchChannelOptions() = default;
    DispatchChannelOptions(int ct, int t, int mr)
        : connectTimeoutMs(ct), timeoutMs(t), maxRetry(mr) {}
};

/**
 * @brief 作业分发 Channel 管理器
 *
 * 管理基于 workers.list 命名服务的 dispatch Channel。
 */
class DispatchChannelManager {
public:
    explicit DispatchChannelManager(const DispatchChannelOptions& channelOpts);

    ~DispatchChannelManager() = default;

    DispatchChannelManager(const DispatchChannelManager&) = delete;
    DispatchChannelManager& operator=(const DispatchChannelManager&) = delete;

    /// 初始化默认 dispatch Channel（基于 workers.list 文件命名服务）
    bool InitDefaultChannel(const std::string& workerFile,
                            const std::string& loadBalancer = "rr");

    /**
     * @brief 获取分发 Channel
     *
     * 当前所有 Worker 均支持全量算法，统一返回默认 Channel。
     * @param algorithm 算法名（当前未使用，保留参数以兼容 ChannelProvider 回调签名）
     * @return 默认 dispatch Channel，未初始化时返回 nullptr
     */
    brpc::Channel* GetChannelForAlgorithm(const std::string& algorithm);

private:
    DispatchChannelOptions m_channelOpts;
    std::unique_ptr<brpc::Channel> m_defaultChannel;
};

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
