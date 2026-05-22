/**
 * @file service/WorkerRegistry.h
 * @brief Worker 注册表抽象接口
 *
 * 定义 Worker 注册/注销的抽象接口，支持不同后端实现：
 * - FileWorkerRegistry：基于文件列表（brpc file:// 命名服务）
 */

#ifndef DCP_MASTER_WORKER_REGISTRY_H
#define DCP_MASTER_WORKER_REGISTRY_H

#include <string>
#include <vector>

namespace dcp {

/**
 * @brief Worker 注册表抽象接口
 *
 * 职责：管理 Worker endpoint 的注册与查询，供 JobRuntime 和 DispatchChannelManager 使用。
 */
class WorkerRegistry {
public:
    virtual ~WorkerRegistry() = default;

    /**
     * @brief 注册 Worker
     * @param endpoint Worker 地址（ip:port）
     * @param algorithms 支持的算法列表
     * @return true 成功
     */
    virtual bool Register(const std::string& endpoint,
                          const std::vector<std::string>& algorithms) = 0;

    /**
     * @brief 注销 Worker
     * @param endpoint Worker 地址
     * @return true 找到并移除
     */
    virtual bool Unregister(const std::string& endpoint) = 0;

    /**
     * @brief 检查是否有 Worker 支持指定算法
     */
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;

    /**
     * @brief 列出所有算法及对应的 Worker 数量
     */
    virtual std::vector<std::pair<std::string, int>> ListAlgorithms() const = 0;

    /**
     * @brief 获取 Worker 总数
     */
    virtual size_t GetWorkerCount() const = 0;

    /**
     * @brief 获取供 Channel 初始化的命名服务 URL
     * @param algorithm 算法名，空字符串表示默认列表
     */
    virtual std::string GetNamingServiceUrl(const std::string& algorithm) const = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_REGISTRY_H
