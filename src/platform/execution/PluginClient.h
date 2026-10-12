/**
 * @file PluginClient.h
 * @brief 节点到 Plugin v8 进程的 RPC Client
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "PluginTypes.h"
#include "contracts/ExecutionContract.h"
#include "transport/TaskStream.h"

namespace dcp {

struct PluginClientOptions
{
    int connectTimeoutMs = 3000;
    int rpcTimeoutMs = 120000;
    std::chrono::milliseconds probeTimeout{3000};
    /// 发布缓存时校验实时目录；调用在客户端缓存锁内，目录移除回调必须在目录锁外。
    std::function<bool(const node_execution::RuntimeToken&)> isCurrent{};
};

/** @brief 校验 RPC 超时及 Probe 毫秒范围；无效时抛出 std::invalid_argument。 */
void ValidatePluginClientOptions(const PluginClientOptions& options);

/** @brief 管理到 Plugin v8 进程的 Channel、Probe 与单次 Execute。 */
class PluginClient
{
public:
    explicit PluginClient(PluginClientOptions options = {});
    ~PluginClient();

    PluginClient(const PluginClient&) = delete;
    PluginClient& operator=(const PluginClient&) = delete;

    /** @brief 通过 v8 探测并校验完整描述、实际实例与运维名称。 */
    PluginProbeResult Probe(const std::string& endpoint);
    /** @brief 转发业务字节；期限涵盖本跳发起，完成前及发起尾部拥有全部 RPC 资源，不重发。 */
    void ExecuteAsync(
        node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
        node_execution::TimePoint deadline, execution_contract::ExecutionDone done
    );
    /**
     * @brief 按目标身份移除缓存 Channel；返回是否实际移除
     * @note 只删除容器持有的引用；已在途调用继续持有自己的 shared_ptr，不强制销毁
     */
    /** @brief 在既有准确通道上绑定中转下游；成功只证明握手，正文及结果由同一流交付。 */
    std::optional<TaskReport> OpenStream(
        const node_execution::PluginTarget& target, execution_contract::ExecutionAuthorization metadata,
        node_execution::TimePoint deadline, TaskRelay::Session& relay
    );
    /** @brief 同一次调用推送本地输入，完整结果直接写入调用方接收端口；不发布或直取远端引用。 */
    void ExecuteTaskAsync(
        const node_execution::PluginTarget& target, execution_contract::ExecutionAuthorization metadata,
        payload::Payload input, std::chrono::steady_clock::time_point deadline, TaskStream& streams,
        TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    bool RemoveChannel(const node_execution::PluginTarget& target);
    void ClearChannels();
    /** @brief 当前缓存的 Channel 条目数，供收敛断言与容量指标使用 */
    std::size_t ChannelCount() const;

private:
    struct ChannelEntry;
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(const node_execution::PluginTarget& target);

    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H
