/**
 * @file RemoteJobExecutor.h
 * @brief RPC 作业执行器
 *
 * 分布式模式下通过 brpc 调用 Worker 执行作业。
 * 使用 ChannelProvider 回调获取 brpc Channel，不拥有 Channel 生命周期。
 */

#ifndef DCP_MASTER_SCHEDULER_REMOTE_JOB_EXECUTOR_H
#define DCP_MASTER_SCHEDULER_REMOTE_JOB_EXECUTOR_H

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <brpc/channel.h>

#include "Executor/JobExecutor.h"

namespace dcp {

/**
 * @brief Channel 获取回调类型
 *
 * 获取指定插件的 Worker 直连 Channel，由 JobManager 的调度装配提供。
 * 返回 nullptr 表示无可用 Channel。
 */
/** @brief 选中的 Worker 直连目标 */
struct RemoteWorkerTarget
{
    std::string endpoint;
    brpc::Channel* channel = nullptr;
};

using TargetedChannelProvider = std::function<std::optional<RemoteWorkerTarget>(
    const std::string& pluginId, const std::vector<std::string>& excludedEndpoints)>;
using PluginInfoProvider = std::function<std::vector<dcp::v1::PluginInfo>()>;

/**
 * @class RemoteJobExecutor
 * @brief RPC 作业执行器
 *
 * 通过 brpc 调用远程 Worker 执行作业，适用于分布式模式。
 * 不拥有 Channel，通过 ChannelProvider 回调在每次执行时获取。
 */
class RemoteJobExecutor : public JobExecutor
{
public:
    /**
     * @brief 构造函数
     *
     * @param channelProvider Channel 获取回调，必须非空
     * @param maxRetries RPC 传输失败时的最大重试次数（默认 2）
     */
    /** @brief 使用插件亲和目标选择器构造分布式执行器 */
    explicit RemoteJobExecutor(TargetedChannelProvider targetProvider, PluginInfoProvider pluginInfoProvider = {},
                               int maxRetries = 2);

    ~RemoteJobExecutor() override = default;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const override;

private:
    TargetedChannelProvider m_targetProvider;
    PluginInfoProvider m_pluginInfoProvider;
    int m_maxRetries;  ///< RPC 传输失败时的最大重试次数
};

}  // namespace dcp

#endif  // DCP_MASTER_SCHEDULER_REMOTE_JOB_EXECUTOR_H
