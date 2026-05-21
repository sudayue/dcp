/**
 * @file DispatchChannelManager.h
 * @brief 作业分发 Channel 管理器
 *
 * 封装 brpc Channel 的创建、缓存和路由逻辑。
 * 支持默认 Channel（workers.list）和按算法 Channel（workers.<algo>.list）。
 *
 * @section channel_manager_lifecycle 生命周期
 *
 * 1. 构造：设置 Channel 配置选项
 * 2. InitDefaultChannel：初始化默认分发 Channel
 * 3. 运行：GetChannelForAlgorithm 按需创建算法 Channel
 * 4. 析构：自动释放所有 Channel
 */

#ifndef DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
#define DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>

#include "runtime/JobRuntime.h"

namespace dcp {

/**
 * @struct DispatchChannelOptions
 * @brief 作业分发 Channel 的配置选项
 */
struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

/**
 * @class DispatchChannelManager
 * @brief 管理作业分发到 Worker 的 brpc Channel
 *
 * 提供默认 Channel 和按算法 Channel 的创建与缓存。
 * Channel 使用 file:// 命名服务发现 Worker endpoint。
 */
class DispatchChannelManager {
public:
    /**
     * @brief 构造函数
     * @param channelOpts Channel 配置选项
     * @param jobRuntime JobRuntime 指针（用于获取算法列表路径）
     */
    DispatchChannelManager(const DispatchChannelOptions& channelOpts,
                           JobRuntime* jobRuntime);

    ~DispatchChannelManager() = default;

    // 禁止拷贝
    DispatchChannelManager(const DispatchChannelManager&) = delete;
    DispatchChannelManager& operator=(const DispatchChannelManager&) = delete;

    /**
     * @brief 初始化默认分发 Channel
     *
     * 使用 workers.list 文件创建 Channel，采用 Round-Robin 负载均衡。
     *
     * @param workerFile Worker 列表文件路径
     * @param loadBalancer 负载均衡策略，默认 "rr"
     * @return true 成功，false 失败
     */
    bool InitDefaultChannel(const std::string& workerFile,
                            const std::string& loadBalancer = "rr");

    /**
     * @brief 获取指定算法的 Channel
     *
     * 优先返回按算法路由的 Channel，若不存在则尝试创建。
     * 创建失败时回退到默认 Channel。
     *
     * @param algorithm 算法名称
     * @return Channel 指针，可能为 nullptr（无默认 Channel 时）
     */
    brpc::Channel* GetChannelForAlgorithm(const std::string& algorithm);

    /**
     * @brief 确保指定算法的 Channel 存在
     *
     * 按需创建算法专属 Channel。
     *
     * @param algorithm 算法名称
     * @return true Channel 已就绪，false 创建失败
     */
    bool EnsureAlgorithmChannel(const std::string& algorithm);

private:
    DispatchChannelOptions m_channelOpts;
    JobRuntime* m_jobRuntime;
    std::unique_ptr<brpc::Channel> m_defaultChannel;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_algorithmChannels;
    mutable std::mutex m_channelMutex;  ///< 保护 m_algorithmChannels 的并发访问
};

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_DISPATCH_CHANNEL_MANAGER_H
