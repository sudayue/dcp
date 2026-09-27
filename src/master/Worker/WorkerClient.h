/**
 * @file WorkerClient.h
 * @brief Master 到 Worker v2 异步计算客户端
 */

#ifndef DCP_MASTER_WORKER_WORKER_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_CLIENT_H

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

#include "Job/JobTypes.h"

namespace brpc {
class Channel;
}

namespace dcp {

/** @brief Worker v2 客户端配置 */
struct WorkerClientOptions
{
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
};

/** @brief 封装 Master 到固定 Worker endpoint 的单次 v2 Calculate 调用 */
class WorkerClient
{
public:
    explicit WorkerClient(WorkerClientOptions options = {});
    ~WorkerClient();

    WorkerClient(const WorkerClient&) = delete;
    WorkerClient& operator=(const WorkerClient&) = delete;

    /** @brief 执行一次异步计算；Controller 固定禁用自动重试 */
    void CalculateAsync(WorkerDispatchTarget target, execution_contract::ExecutionCommand command,
                        execution_contract::ExecutionDone done);

    /**
     * @brief 按目标身份无条件移除缓存 Channel；返回是否实际移除
     *
     * 由目录驱动的会话移除事件（心跳过期、实例替换、显式失效）调用，使缓存与目录
     * 收敛。按 endpoint + instanceId 精确匹配，因此旧实例的迟到移除事件不会误删新实例。
     *
     * @note 只删除容器持有的引用；已在途调用继续持有自己的 shared_ptr<ChannelEntry>，
     *   不强制销毁也不中断其 RPC
     */
    bool RemoveChannel(const WorkerDispatchTarget& target);

    /** @brief 当前缓存的 Channel 条目数，供收敛断言与容量指标使用 */
    std::size_t ChannelCount() const;

private:
    friend class WorkerClientTestPeer;

    /** @brief 调用持有条目直到 RPC 返回；缓存淘汰不影响在途调用 */
    struct ChannelEntry
    {
        ChannelEntry();
        ~ChannelEntry();
        std::unique_ptr<brpc::Channel> channel;
    };

    using ChannelKey = std::pair<std::string, std::string>;

    /** @brief 在锁外初始化，按 endpoint 与实例身份复用通道 */
    std::shared_ptr<ChannelEntry> GetChannel(const WorkerDispatchTarget& target);
    /** @brief 仅删除本次调用使用的条目，保留随后创建的通道 */
    struct Impl;
    static void RemoveChannel(const std::shared_ptr<Impl>& impl, const WorkerDispatchTarget& target,
                              const std::shared_ptr<ChannelEntry>& entry);

    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_CLIENT_H
