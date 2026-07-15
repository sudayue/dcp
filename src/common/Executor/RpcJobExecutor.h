/**
 * @file RpcJobExecutor.h
 * @brief RPC 作业执行器
 *
 * 分布式模式下通过 brpc 调用 Worker 执行作业。
 * 使用 ChannelProvider 回调获取 brpc Channel，不拥有 Channel 生命周期。
 */

#ifndef DCP_COMMON_EXECUTOR_RPC_JOB_EXECUTOR_H
#define DCP_COMMON_EXECUTOR_RPC_JOB_EXECUTOR_H

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <brpc/channel.h>

#include "JobExecutor.h"

namespace dcp {

/**
 * @brief Channel 获取回调类型
 *
 * 获取分发用的 brpc Channel（基于 workers.list 的 rr 负载均衡通道），由 MasterServiceImpl 提供。
 * 返回 nullptr 表示无可用 Channel。
 */
using ChannelProvider = std::function<brpc::Channel*()>;

/** @brief 选中的 Worker 直连目标 */
struct RpcWorkerTarget
{
    std::string endpoint;
    brpc::Channel* channel = nullptr;
};

using TargetedChannelProvider = std::function<std::optional<RpcWorkerTarget>(
    const std::string& pluginId, const std::vector<std::string>& excludedEndpoints)>;
using PluginInfoProvider = std::function<std::vector<dcp::v1::PluginInfo>()>;

/**
 * @class RpcJobExecutor
 * @brief RPC 作业执行器
 *
 * 通过 brpc 调用远程 Worker 执行作业，适用于分布式模式。
 * 不拥有 Channel，通过 ChannelProvider 回调在每次执行时获取。
 */
class RpcJobExecutor : public JobExecutor
{
public:
    /**
     * @brief 构造函数
     *
     * @param channelProvider Channel 获取回调，必须非空
     * @param maxRetries RPC 传输失败时的最大重试次数（默认 2）
     */
    explicit RpcJobExecutor(ChannelProvider channelProvider, int maxRetries = 2);

    /** @brief 使用插件亲和目标选择器构造分布式执行器 */
    explicit RpcJobExecutor(TargetedChannelProvider targetProvider, PluginInfoProvider pluginInfoProvider = {},
                            int maxRetries = 2);

    ~RpcJobExecutor() override = default;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const override;

private:
    TargetedChannelProvider m_targetProvider;
    PluginInfoProvider m_pluginInfoProvider;
    int m_maxRetries;  ///< RPC 传输失败时的最大重试次数
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_RPC_JOB_EXECUTOR_H
