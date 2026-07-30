/**
 * @file PluginChannelPool.cpp
 * @brief Plugin 反向 RPC Channel 池实现
 */

#include "PluginChannelPool.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "Log/Log.h"
namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

}  // namespace

PluginChannelPool::PluginChannelPool(PluginChannelPoolOptions options) : m_options(std::move(options))
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
    m_options.maxRetry = std::max(0, m_options.maxRetry);
}

std::shared_ptr<PluginChannelEntry> PluginChannelPool::GetOrCreate(const PluginRoute& route)
{
    const std::string channelKey = BuildKey(route);
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto channel = m_channels.find(channelKey);
        if (channel != m_channels.end()) {
            return channel->second;
        }
    }

    auto candidate = std::make_shared<PluginChannelEntry>();
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.timeout_ms = m_options.rpcTimeoutMs;
    options.max_retry = m_options.maxRetry;
    if (candidate->channel.Init(route.advertisedEndpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化插件 Channel: endpoint=%s", route.advertisedEndpoint.c_str());
        return nullptr;
    }
    candidate->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&candidate->channel);

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto [channel, inserted] = m_channels.emplace(channelKey, candidate);
    if (inserted) {
        INFOLOG("插件 Channel 已创建: endpoint=%s instance_id=%s", route.advertisedEndpoint.c_str(),
                route.instanceId.c_str());
    }
    return channel->second;
}

void PluginChannelPool::Remove(const PluginRoute& route)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_channels.erase(BuildKey(route));
}

void PluginChannelPool::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_channels.clear();
}

std::size_t PluginChannelPool::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_channels.size();
}

std::string PluginChannelPool::BuildKey(const PluginRoute& route)
{
    return route.advertisedEndpoint + "|" + route.instanceId;
}

}  // namespace dcp
