/**
 * @file PluginClient.h
 * @brief Worker 到 Plugin v2 进程的 RPC Client
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
#define DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "common/Execution/ExecutionContract.h"
#include "plugins/PluginConstants.h"

#include "PluginTypes.h"

namespace dcp {

struct PluginClientOptions
{
    int connectTimeoutMs = dcp::kPluginConnectTimeoutMs;
    int rpcTimeoutMs = static_cast<int>(dcp::kDefaultPluginCalculateTimeoutMs);
    std::chrono::milliseconds probeTimeout{dcp::kPluginConnectTimeoutMs};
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
    execution_contract::ExecutionOutcome Calculate(const worker::PluginTarget& target, std::string_view payloadJson);
    bool RemoveChannel(const worker::PluginTarget& target);
    void ClearChannels();

private:
    struct ChannelEntry;
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(const worker::PluginTarget& target);
    void RemoveChannel(const worker::PluginTarget& target, const std::shared_ptr<ChannelEntry>& entry);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
