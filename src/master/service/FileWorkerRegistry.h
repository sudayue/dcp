/**
 * @file service/FileWorkerRegistry.h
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
#include "WorkerRegistry.h"

namespace dcp {

class FileWorkerRegistry : public WorkerRegistry {
public:
    /**
     * @param workerListPath 默认 workers.list 文件路径，空路径表示本地模式
     */
    explicit FileWorkerRegistry(const std::string& workerListPath);
    ~FileWorkerRegistry() override;

    bool Register(const std::string& endpoint,
                  const std::vector<std::string>& algorithms) override;

    bool Unregister(const std::string& endpoint) override;

    bool HasAlgorithm(const std::string& algorithm) const override;

    std::vector<std::pair<std::string, int>> ListAlgorithms() const override;

    size_t GetWorkerCount() const override;

    std::string GetNamingServiceUrl(const std::string& algorithm) const override;

private:
    static bool IsSafeAlgorithmName(const std::string& name);
    std::string GetAlgorithmListPath(const std::string& algorithm) const;

    void AddWorkerToFile(const std::string& endpoint);
    bool RemoveWorkerFromFile(const std::string& endpoint);
    std::vector<std::string> ReadWorkerEndpoints() const;
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);
    void AddWorkerToAlgorithmFile(const std::string& algorithm, const std::string& endpoint);
    void RemoveWorkerFromAlgorithmFiles(const std::string& endpoint);
    bool EnsureDirectoryExists(const std::string& filePath);

    std::string m_workerListPath;
    mutable bthread_mutex_t m_mutex;
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;
};

}  // namespace dcp

#endif  // DCP_MASTER_FILE_WORKER_REGISTRY_H
