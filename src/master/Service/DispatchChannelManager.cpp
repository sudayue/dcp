/**
 * @file DispatchChannelManager.cpp
 * @brief 作业分发 Channel 管理器实现
 *
 * 管理 Worker 直连 Channel，并保留基于 workers.list 的兼容 Channel。
 */

#include "DispatchChannelManager.h"

#include <memory>
#include <mutex>
#include "Log/Log.h"

namespace dcp {

DispatchChannelManager::DispatchChannelManager(const DispatchChannelOptions& channelOpts) : m_channelOpts(channelOpts)
{
}

/// 将 DispatchChannelOptions 转换为 brpc::ChannelOptions
static void BuildChannelOptions(const DispatchChannelOptions& opts, brpc::ChannelOptions* out)
{
    out->connection_type = brpc::CONNECTION_TYPE_POOLED;
    out->hc_option.health_check_path = "/health";
    out->enable_circuit_breaker = true;
    out->connect_timeout_ms = opts.connectTimeoutMs;
    out->timeout_ms = opts.timeoutMs;
    out->max_retry = opts.maxRetry;
}

bool DispatchChannelManager::InitDefaultChannel(const std::string& workerFile, const std::string& loadBalancer)
{
    m_defaultChannel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    BuildChannelOptions(m_channelOpts, &options);

    std::string namingService = "file://" + workerFile;
    if (m_defaultChannel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        ERRLOG("Failed to init dispatch channel: %s", namingService.c_str());
        return false;
    }
    INFOLOG("Dispatch channel initialized: naming_service=%s, load_balancer=%s", namingService.c_str(),
            loadBalancer.c_str());
    return true;
}

brpc::Channel* DispatchChannelManager::GetChannel()
{
    return m_defaultChannel.get();
}

brpc::Channel* DispatchChannelManager::GetChannel(const std::string& endpoint)
{
    if (endpoint.empty()) {
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto channelIterator = m_endpointChannels.find(endpoint);
    if (channelIterator != m_endpointChannels.end()) {
        return channelIterator->second.get();
    }

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    BuildChannelOptions(m_channelOpts, &options);
    if (channel->Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化 Worker 直连 Channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }
    brpc::Channel* result = channel.get();
    m_endpointChannels.emplace(endpoint, std::move(channel));
    return result;
}

}  // namespace dcp
