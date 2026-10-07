/**
 * @file PluginClient.h
 * @brief Worker 到 Plugin v3 进程的 RPC Client
 */

#ifndef DCP_PLATFORM_RPC_PLUGIN__PLUGIN_CLIENT_H
#define DCP_PLATFORM_RPC_PLUGIN__PLUGIN_CLIENT_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "common/Execution/ExecutionContract.h"
#include "core/execution/PluginTypes.h"
#include "plugin/PluginConstants.h"

namespace dcp {

struct PluginClientOptions
{
    int connectTimeoutMs = dcp::kPluginConnectTimeoutMs;
    int rpcTimeoutMs = static_cast<int>(dcp::kDefaultPluginCalculateTimeoutMs);
    std::chrono::milliseconds probeTimeout{dcp::kPluginConnectTimeoutMs};
    /// 发布缓存时校验实时目录；调用在客户端缓存锁内，目录移除回调必须在目录锁外。
    std::function<bool(const worker::RuntimeToken&)> isCurrent{};
};

/** @brief 校验 RPC 超时及 Probe 毫秒范围；无效时抛出 std::invalid_argument。 */
void ValidatePluginClientOptions(const PluginClientOptions& options);

/** @brief 管理到 Plugin v3 进程的 Channel、Probe 与单次 Execute。 */
class PluginClient
{
public:
    explicit PluginClient(PluginClientOptions options = {});
    ~PluginClient();

    PluginClient(const PluginClient&) = delete;
    PluginClient& operator=(const PluginClient&) = delete;

    /** @brief 通过 v3 探测并校验完整描述、实际实例与运维名称。 */
    PluginProbeResult Probe(const std::string& endpoint);
    /** @brief 转发业务字节；期限涵盖本跳发起，完成前及发起尾部拥有全部 RPC 资源，不重发。 */
    void ExecuteAsync(
        worker::PluginTarget target, execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
        execution_contract::ExecutionDone done
    );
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

    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_PLUGIN__PLUGIN_CLIENT_H
