/**
 * @file DispatchChannelManager.h
 * @brief 作业分发 Channel 管理器
 */

#ifndef DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
#define DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H

#include <bthread/mutex.h>
#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>

namespace dcp {

class WorkerRegistry;

struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

class DispatchChannelManager {
public:
    DispatchChannelManager(const DispatchChannelOptions& channelOpts,
                           WorkerRegistry* workerRegistry);

    ~DispatchChannelManager() = default;

    DispatchChannelManager(const DispatchChannelManager&) = delete;
    DispatchChannelManager& operator=(const DispatchChannelManager&) = delete;

    bool InitDefaultChannel(const std::string& workerFile,
                            const std::string& loadBalancer = "rr");

    brpc::Channel* GetChannelForAlgorithm(const std::string& algorithm);

    bool EnsureAlgorithmChannel(const std::string& algorithm);

private:
    DispatchChannelOptions m_channelOpts;
    WorkerRegistry* m_workerRegistry;
    std::unique_ptr<brpc::Channel> m_defaultChannel;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_algorithmChannels;
    mutable bthread::Mutex m_channelMutex;
};

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
