/**
 * @file WorkerRegistry.h
 * @brief Worker 注册表管理器头文件
 *
 * 本文件定义了 WorkerRegistry 类，管理 workers.list 文件供 brpc file:// 命名服务使用。
 * 当 Worker 注册或下线时，更新文件内容，brpc 会自动重新加载。
 *
 * @see brpc file:// 命名服务
 */

#ifndef DCP_MANAGER_CORE_WORKER_REGISTRY_H
#define DCP_MANAGER_CORE_WORKER_REGISTRY_H

#include <mutex>
#include <string>
#include <vector>

namespace dcp {

/**
 * @class WorkerRegistry
 * @brief Worker 注册表管理器
 *
 * 管理 workers.list 文件，供 brpc file:// 命名服务使用。
 * 
 * 职责边界：
 * - 只管文件内容的增删（endpoint）
 * - 不管节点健康状态（由 brpc 自动处理）
 *
 * 文件格式（brpc file:// 命名服务）：
 * - 每行一个 Worker 地址，格式为 "ip:port"
 * - # 开头的行为注释
 * - 文件更新时 brpc 自动重新加载
 *
 * 设计要点：
 * 1. 线程安全：所有公有方法加锁
 * 2. 幂等操作：AddWorker 检查重复后才追加
 * 3. 原子写入：先写临时文件再 rename
 */
class WorkerRegistry {
public:
    /**
     * @brief 构造函数
     */
    WorkerRegistry();

    /**
     * @brief 析构函数
     */
    ~WorkerRegistry();

    /**
     * @brief 初始化注册表
     * @param filePath Worker 列表文件路径，如 "./config/workers.list"
     * @return true 成功，false 失败
     */
    bool Init(const std::string& filePath);

    /**
     * @brief 添加 Worker（幂等）
     * @param endpoint Worker 地址，如 "127.0.0.1:8710"
     *
     * 如果 endpoint 已存在，则跳过（幂等）。
     */
    void AddWorker(const std::string& endpoint);

    /**
     * @brief 移除 Worker
     * @param endpoint Worker 地址
     *
     * 用于 Worker 主动注销场景（非超时）。
     * 超时场景由 brpc 自动标记为不可用，无需调用此方法。
     */
    void RemoveWorker(const std::string& endpoint);

private:
    /**
     * @brief 读取文件中的所有 endpoint
     * @return endpoint 列表
     */
    std::vector<std::string> ReadEndpoints();

    /**
     * @brief 重写整个文件
     * @param endpoints 要写入的 endpoint 列表
     */
    void RewriteFile(const std::vector<std::string>& endpoints);

    /**
     * @brief 确保目录存在
     * @param filePath 文件路径
     * @return true 成功，false 失败
     */
    static bool EnsureDirectoryExists(const std::string& filePath);

    std::string m_filePath;       ///< Worker 列表文件路径
    mutable std::mutex m_mutex;   ///< 互斥锁
};

}  // namespace dcp

#endif  // DCP_MANAGER_CORE_WORKER_REGISTRY_H
