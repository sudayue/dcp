/**
 * @file DispatchChannelManager.cpp
 * @brief 作业分发 Channel 管理器实现
 *
 * 管理默认 dispatch Channel，基于 workers.list 命名服务。
 * 所有 Worker 均支持全量算法，无需维护算法专用 Channel。
 */

#include "DispatchChannelManager.h"

#include "compat/MemoryCompat.h"
#include "utils/log.h"

namespace dcp {

DispatchChannelManager::DispatchChannelManager(const DispatchChannelOptions& channelOpts)
    : m_channelOpts(channelOpts) {}

/// 将 DispatchChannelOptions 转换为 brpc::ChannelOptions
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
    m_defaultChannel = dcp::make_unique<brpc::Channel>();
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

brpc::Channel* DispatchChannelManager::GetChannelForAlgorithm(const std::string& /*algorithm*/) {
    return m_defaultChannel.get();
}

}  // namespace dcp
