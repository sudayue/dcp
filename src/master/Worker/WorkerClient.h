/**
 * @file WorkerClient.h
 * @brief Master 到 Worker v2 同步计算客户端
 */

#ifndef DCP_MASTER_WORKER_WORKER_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_CLIENT_H

#include <map>
#include <memory>
#include <string>
#include <utility>

#include <bthread/mutex.h>
#include <brpc/channel.h>

#include "Job/JobTypes.h"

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

    WorkerClient(const WorkerClient&) = delete;
    WorkerClient& operator=(const WorkerClient&) = delete;

    /** @brief 执行一次同步计算；Controller 固定禁用自动重试 */
    execution_contract::ExecutionOutcome Calculate(const WorkerDispatchTarget& target,
                                                   const execution_contract::ExecutionCommand& command);

private:
    friend class WorkerClientTestPeer;

    /** @brief 调用持有条目直到 RPC 返回；缓存淘汰不影响在途调用 */
    struct ChannelEntry
    {
        brpc::Channel channel;
    };

    using ChannelKey = std::pair<std::string, std::string>;

    /** @brief 在锁外初始化，按 endpoint 与实例身份复用通道 */
    std::shared_ptr<ChannelEntry> GetChannel(const WorkerDispatchTarget& target);
    /** @brief 仅删除本次调用使用的条目，保留随后创建的通道 */
    void RemoveChannel(const WorkerDispatchTarget& target, const std::shared_ptr<ChannelEntry>& entry);

    WorkerClientOptions m_options;
    bthread::Mutex m_mutex;
    std::map<ChannelKey, std::shared_ptr<ChannelEntry>> m_channels;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_CLIENT_H
