/**
 * @file DispatchChannelManager.cpp
 * @brief 作业分发 Channel 管理器实现
 */

#include "DispatchChannelManager.h"

#include <filesystem>

#include "utils/log.h"

namespace dcp {

DispatchChannelManager::DispatchChannelManager(const DispatchChannelOptions& channelOpts,
                                               JobRuntime* jobRuntime)
    : m_channelOpts(channelOpts),
      m_jobRuntime(jobRuntime) {}

bool DispatchChannelManager::InitDefaultChannel(const std::string& workerFile,
                                                 const std::string& loadBalancer) {
    m_defaultChannel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.hc_option.health_check_path = "/health";
    options.enable_circuit_breaker = true;
    options.connect_timeout_ms = m_channelOpts.connectTimeoutMs;
    options.timeout_ms = m_channelOpts.timeoutMs;
    options.max_retry = m_channelOpts.maxRetry;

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
    // 快速路径：已存在则直接返回
    {
        std::lock_guard<std::mutex> lock(m_channelMutex);
        if (m_algorithmChannels.count(algorithm)) return true;
    }

    std::string listPath = m_jobRuntime->GetAlgorithmListPath(algorithm);
    if (listPath.empty() || !std::filesystem::exists(listPath)) return false;

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.hc_option.health_check_path = "/health";
    options.enable_circuit_breaker = true;
    options.connect_timeout_ms = m_channelOpts.connectTimeoutMs;
    options.timeout_ms = m_channelOpts.timeoutMs;
    options.max_retry = m_channelOpts.maxRetry;

    std::string namingService = "file://" + listPath;
    if (channel->Init(namingService.c_str(), "rr", &options) != 0) {
        ERRLOG("Failed to init algorithm channel: %s", namingService.c_str());
        return false;
    }
    INFOLOG("Algorithm channel initialized: algorithm=%s, naming_service=%s",
            algorithm.c_str(), namingService.c_str());

    // 写路径：双重检查后插入
    {
        std::lock_guard<std::mutex> lock(m_channelMutex);
        if (m_algorithmChannels.count(algorithm)) return true;  // 已由其他线程创建
        m_algorithmChannels[algorithm] = std::move(channel);
    }
    return true;
}

brpc::Channel* DispatchChannelManager::GetChannelForAlgorithm(const std::string& algorithm) {
    {
        std::lock_guard<std::mutex> lock(m_channelMutex);
        auto it = m_algorithmChannels.find(algorithm);
        if (it != m_algorithmChannels.end()) {
            return it->second.get();
        }
    }
    // 不在锁内调用 EnsureAlgorithmChannel，避免长时间持锁
    if (EnsureAlgorithmChannel(algorithm)) {
        std::lock_guard<std::mutex> lock(m_channelMutex);
        auto it = m_algorithmChannels.find(algorithm);
        if (it != m_algorithmChannels.end()) {
            return it->second.get();
        }
    }
    return m_defaultChannel.get();
}

}  // namespace dcp
