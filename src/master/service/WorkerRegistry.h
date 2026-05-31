/**
 * @file service/WorkerRegistry.h
 * @brief 基于文件的 Worker 注册表实现
 *
 * 通过 workers.list 和 workers.<algorithm>.list 文件维护 Worker 列表，
 * 配合 brpc file:// 命名服务使用。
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

    bool Register(const std::string& endpoint,
                  const std::vector<std::string>& algorithms);

    bool Unregister(const std::string& endpoint);

    bool HasAlgorithm(const std::string& algorithm) const;

    std::vector<std::pair<std::string, int>> ListAlgorithms() const;

    size_t GetWorkerCount() const;

    std::string GetNamingServiceUrl(const std::string& algorithm) const;

private:
    static bool IsSafeAlgorithmName(const std::string& name);
    std::string GetAlgorithmListPath(const std::string& algorithm) const;
    std::vector<std::string> ReadWorkerEndpoints() const;
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);

    std::string m_workerListPath;
    mutable bthread_mutex_t m_mutex;
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;
};

}  // namespace dcp

#endif  // DCP_MASTER_FILE_WORKER_REGISTRY_H
