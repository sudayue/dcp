/**
 * @file PluginChannelPool.h
 * @brief Plugin 反向 RPC Channel 池
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_CHANNEL_POOL_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_CHANNEL_POOL_H

#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/mutex.h>

#include "Plugin/PluginRegistry.h"
#include "plugin_runtime.pb.h"

namespace dcp {

struct PluginChannelPoolOptions
{
    int connectTimeoutMs = 3000;  ///< Plugin Channel 建连超时（ms）
    int rpcTimeoutMs = 120000;    ///< Plugin RPC 默认 deadline（ms）
    int maxRetry = 0;             ///< Plugin RPC 自动重试次数，默认禁用以避免重复执行
};

/**
 * @brief 单个 Plugin 实例的反向 RPC 通道
 */
struct PluginChannelEntry
{
    brpc::Channel channel;
    std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
};

/**
 * @brief 按 endpoint + instance_id 缓存 Plugin 反向 RPC 通道
 */
class PluginChannelPool
{
public:
    /** @brief 创建采用指定 Channel 策略的缓存池 */
    explicit PluginChannelPool(PluginChannelPoolOptions options = {});
    /** @brief 销毁缓存池及所有 Channel */
    ~PluginChannelPool() = default;

    /** @brief 禁止复制 Channel 池 */
    PluginChannelPool(const PluginChannelPool&) = delete;
    /** @brief 禁止复制赋值 Channel 池 */
    PluginChannelPool& operator=(const PluginChannelPool&) = delete;

    /**
     * @brief 获取或创建精确 Plugin 实例的通道
     * @return 创建失败时返回空指针
     */
    std::shared_ptr<PluginChannelEntry> GetOrCreate(const PluginRoute& route);

    /** @brief 删除精确 Plugin 实例的缓存通道 */
    void Remove(const PluginRoute& route);

    /** @brief 清空全部缓存通道 */
    void Clear();

    /** @brief 返回当前缓存通道数量 */
    std::size_t Count() const;

private:
    /** @brief 构造 endpoint 与实例 ID 组成的精确缓存键 */
    static std::string BuildKey(const PluginRoute& route);

    mutable bthread::Mutex m_mutex;
    PluginChannelPoolOptions m_options;
    std::unordered_map<std::string, std::shared_ptr<PluginChannelEntry>> m_channels;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_CHANNEL_POOL_H
