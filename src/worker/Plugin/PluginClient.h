/**
 * @file PluginClient.h
 * @brief Worker 到 Plugin 进程的唯一 RPC Client
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
#define DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include <bthread/mutex.h>

#include "Plugin/PluginTypes.h"

namespace dcp {

struct PluginClientOptions
{
    int connectTimeoutMs = 3000;
    int rpcTimeoutMs = 120000;
    int maxRetry = 0;
    std::chrono::milliseconds handshakeTimeout{3000};
    std::chrono::milliseconds healthTimeout{1000};
};

struct HandshakeResult
{
    bool succeeded = false;
    std::string errorMessage;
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
    kRejected,
};

struct PluginCalculationResult
{
    PluginRpcStatus status = PluginRpcStatus::kTransportFailure;
    std::string resultJson;
    std::string errorMessage;
};

struct PluginStartResult
{
    bool rpcSucceeded = false;
    std::string rpcErrorMessage;
    std::string pluginErrorMessage;
    bool accepted = false;
};

struct PluginQueryResult
{
    bool rpcSucceeded = false;
    std::string rpcErrorMessage;
    bool found = false;
    std::string jobId;
    worker::PluginKind kind = worker::PluginKind::kModel;
    int state = 0;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/**
 * @brief 管理到 Plugin 进程的 brpc Channel 并执行 RPC 调用
 */
class PluginClient
{
public:
    explicit PluginClient(PluginClientOptions options = {});
    ~PluginClient();

    PluginClient(const PluginClient&) = delete;
    PluginClient& operator=(const PluginClient&) = delete;

    HandshakeResult Handshake(const worker::RegisterPluginCommand& command);

    PluginProbeResult Probe(const std::string& endpoint);

    PluginCalculationResult Calculate(const worker::PluginTarget& target, std::string_view payloadJson);

    PluginStartResult Start(const worker::PluginTarget& target, std::string_view executionId,
                            std::string_view payloadJson);

    PluginQueryResult Query(const worker::PluginTarget& target, std::string_view executionId);

    bool Healthy(const worker::RuntimeToken& target);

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
