/**
 * @file DispatchChannelManager.cpp
 * @brief 作业分发 Channel 管理器实现
 */

#include "DispatchChannelManager.h"

#include <filesystem>

#include "service/WorkerRegistry.h"
#include "utils/log.h"

namespace dcp {

DispatchChannelManager::DispatchChannelManager(const DispatchChannelOptions& channelOpts,
                                               WorkerRegistry* workerRegistry)
    : m_channelOpts(channelOpts),
      m_workerRegistry(workerRegistry) {}

static void BuildChannelOptions(const DispatchChannelOptions& opts,
                                brpc::ChannelOptions* out) {
    out->connection_type = brpc::CONNECTION_TYPE_POOLED;
    out->hc_option.health_check_path = "/health";
    out->enable_circuit_breaker = true;
    out->connect_timeout_ms = opts.connectTimeoutMs;
    out->timeout_ms = opts.timeoutMs;
    out->max_retry = opts.maxRetry;
}

bool DispatchChannelManager::InitDefaultChannel(const std::string& workerFile,
                                                 const std::string& loadBalancer) {
    m_defaultChannel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    BuildChannelOptions(m_channelOpts, &options);

    std::string namingService = "file://" + workerFile;
    if (m_defaultChannel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        ERRLOG("Failed to init dispatch channel: %s", namingService.c_str());
        return false;
    }
    INFOLOG("Dispatch channel initialized: naming_service=%s, load_balancer=%s",
            namingService.c_str(), loadBalancer.c_str());
    return true;
}

bool DispatchChannelManager::EnsureAlgorithmChannel(const std::string& algorithm) {
    {
        std::lock_guard<bthread::Mutex> lock(m_channelMutex);
        if (m_algorithmChannels.count(algorithm)) return true;
    }

    if (!m_workerRegistry) return false;

    std::string namingUrl = m_workerRegistry->GetNamingServiceUrl(algorithm);
    if (namingUrl.empty()) return false;

    // 提取文件路径检查存在性
    const std::string prefix = "file://";
    std::string filePath = namingUrl;
    if (filePath.compare(0, prefix.size(), prefix) == 0) {
        filePath = filePath.substr(prefix.size());
    }
    if (!std::filesystem::exists(filePath)) return false;

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    BuildChannelOptions(m_channelOpts, &options);

    if (channel->Init(namingUrl.c_str(), "rr", &options) != 0) {
        ERRLOG("Failed to init algorithm channel: %s", namingUrl.c_str());
        return false;
    }
    INFOLOG("Algorithm channel initialized: algorithm=%s, naming_service=%s",
            algorithm.c_str(), namingUrl.c_str());

    {
        std::lock_guard<bthread::Mutex> lock(m_channelMutex);
        if (m_algorithmChannels.count(algorithm)) return true;
        m_algorithmChannels[algorithm] = std::move(channel);
    }
    return true;
}

brpc::Channel* DispatchChannelManager::GetChannelForAlgorithm(const std::string& algorithm) {
    {
        std::lock_guard<bthread::Mutex> lock(m_channelMutex);
        auto it = m_algorithmChannels.find(algorithm);
        if (it != m_algorithmChannels.end()) {
            return it->second.get();
        }
    }
    if (EnsureAlgorithmChannel(algorithm)) {
        std::lock_guard<bthread::Mutex> lock(m_channelMutex);
        auto it = m_algorithmChannels.find(algorithm);
        if (it != m_algorithmChannels.end()) {
            return it->second.get();
        }
    }
    return m_defaultChannel.get();
}

}  // namespace dcp
