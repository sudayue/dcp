/**
 * @file PluginClient.h
 * @brief Worker 到 Plugin v2 进程的 RPC Client
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
#define DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H

#include <chrono>
#include <cstddef>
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
    /**
     * @brief 按目标身份移除缓存 Channel；返回是否实际移除
     * @note 只删除容器持有的引用；已在途调用继续持有自己的 shared_ptr，不强制销毁
     */
    bool RemoveChannel(const worker::PluginTarget& target);
    void ClearChannels();
    /** @brief 当前缓存的 Channel 条目数，供收敛断言与容量指标使用 */
    std::size_t ChannelCount() const;

private:
    struct ChannelEntry;
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(const worker::PluginTarget& target);
    void RemoveChannel(const worker::PluginTarget& target, const std::shared_ptr<ChannelEntry>& entry);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_CLIENT_H
