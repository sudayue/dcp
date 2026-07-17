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

#include "Application/Execution/ExecutionPort.h"

namespace dcp {

/** @brief 选中的 Worker 直连目标 */
struct RemoteWorkerTarget
{
    std::string endpoint;
    brpc::Channel* channel = nullptr;
};

using TargetedChannelProvider = std::function<std::optional<RemoteWorkerTarget>(
    const std::string& pluginId, const std::vector<std::string>& excludedEndpoints)>;
/**
 * @class RemoteJobExecutor
 * @brief RPC 作业执行器
 *
 * 通过 brpc 调用远程 Worker 执行作业，适用于分布式模式。
 * 不拥有 Channel，通过目标选择回调在每次执行时获取。
 */
class RemoteJobExecutor : public ExecutionPort
{
public:
    /**
     * @brief 使用插件亲和目标选择器构造分布式执行器
     * @param targetProvider Worker 目标选择回调
     * @param maxRetries RPC 传输失败时的最大重试次数（默认 2）
     */
    explicit RemoteJobExecutor(TargetedChannelProvider targetProvider, int maxRetries = 2);

    ~RemoteJobExecutor() override = default;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

private:
    TargetedChannelProvider m_targetProvider;
    int m_maxRetries;  ///< RPC 传输失败时的最大重试次数
};

}  // namespace dcp

#endif  // DCP_MASTER_SCHEDULER_REMOTE_JOB_EXECUTOR_H
