/**
 * @file PluginClient.h
 * @brief Worker 到 Plugin v2 进程的 RPC Client
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
#define DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include <bthread/mutex.h>

#include "plugins/PluginConstants.h"
#include "PluginTypes.h"

namespace dcp {

struct PluginClientOptions
{
    int connectTimeoutMs = dcp::kPluginConnectTimeoutMs;
    int rpcTimeoutMs = static_cast<int>(dcp::kDefaultPluginCalculateTimeoutMs);
    std::chrono::milliseconds probeTimeout{dcp::kPluginConnectTimeoutMs};
};

struct PluginProbeResult
{
    bool transportSucceeded = false;
    PluginInfo plugin;
    std::string instanceId;
    std::string message;
};

enum class PluginRpcStatus
{
    kSucceeded,
    kTransportFailure,
    // RPC 超时（brpc ERPCTIMEDOUT）：可能是慢负载而非实例死亡，不应触发摘除
    kTimeout,
    kUnavailable,
    kRejected,
};

struct PluginCalculationResult
{
    PluginRpcStatus status = PluginRpcStatus::kTransportFailure;
    std::string resultJson;
    std::string errorMessage;
};

/** @brief 管理到 Plugin v2 进程的 Channel、Probe 与单次 Calculate */
class PluginClient
{
public:
    explicit PluginClient(PluginClientOptions options = {});
    ~PluginClient();

    PluginClient(const PluginClient&) = delete;
    PluginClient& operator=(const PluginClient&) = delete;

    PluginProbeResult Probe(const std::string& endpoint);
    PluginCalculationResult Calculate(const worker::PluginTarget& target, std::string_view payloadJson);
    bool RemoveChannel(std::string_view endpoint);
    void ClearChannels();

private:
    struct ChannelEntry;
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(const std::string& endpoint);

    PluginClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, std::shared_ptr<ChannelEntry>> m_channels;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
