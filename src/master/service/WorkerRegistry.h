/**
 * @file service/WorkerRegistry.h
 * @brief 基于文件的 Worker 注册表实现
 *
 * 通过 workers.list 文件维护 Worker 列表；算法列表由 Worker 在插件
 * RegisterModel 成功后通过 UpdateAlgorithms 上报，存于内存供 ListAlgorithms 查询。
 */

#ifndef DCP_MASTER_FILE_WORKER_REGISTRY_H
#define DCP_MASTER_FILE_WORKER_REGISTRY_H

#include <string>
#include <unordered_map>
#include <vector>

#include "bthread/mutex.h"

namespace dcp {

class WorkerRegistry {
public:
    /**
     * @param workerListPath 默认 workers.list 文件路径，空路径表示本地模式
     */
    explicit WorkerRegistry(const std::string& workerListPath);
    ~WorkerRegistry();

    /// 注册 Worker 到 workers.list 文件和内存索引（仅登记 endpoint，算法随后上报）
    bool Register(const std::string& endpoint);

    /// 更新 Worker 上报的算法列表（插件 RegisterModel/UnregisterModel 后聚合上报）
    void UpdateAlgorithms(const std::string& endpoint,
                          const std::vector<std::string>& algorithms);

    /// 从 workers.list 文件和内存索引中注销 Worker
    bool Unregister(const std::string& endpoint);

    /// 列出所有算法及其支持的 Worker 数量（数据来源于 Worker 上报）
    std::vector<std::pair<std::string, int>> ListAlgorithms() const;

    /// 获取已注册 Worker 总数
    size_t GetWorkerCount() const;

    /**
     * @brief 检查指定 endpoint 的 Worker 是否已注册
     */
    bool HasWorker(const std::string& endpoint) const;

    /**
     * @brief 获取所有已注册 Worker 的 endpoint 列表
     */
    std::vector<std::string> GetRegisteredEndpoints() const;

private:
    std::vector<std::string> ReadWorkerEndpoints() const;
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);

    std::string m_workerListPath;
    mutable bthread_mutex_t m_mutex;
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;
};

}  // namespace dcp

#endif  // DCP_MASTER_FILE_WORKER_REGISTRY_H
