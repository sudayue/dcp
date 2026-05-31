/**
 * @file service/WorkerRegistry.cpp
 * @brief 基于文件的 Worker 注册表实现
 *
 * 从 JobRuntime 中提取的 Worker 文件管理逻辑。
 */

#include "WorkerRegistry.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "utils/log.h"

namespace dcp {

bool WorkerRegistry::IsSafeAlgorithmName(const std::string& name) {
    if (name.empty()) return false;
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') {
            return false;
        }
    }
    return true;
}

WorkerRegistry::WorkerRegistry(const std::string& workerListPath)
    : m_workerListPath(workerListPath) {
    bthread_mutex_init(&m_mutex, nullptr);
}

WorkerRegistry::~WorkerRegistry() {
    bthread_mutex_destroy(&m_mutex);
}

bool WorkerRegistry::Register(const std::string& endpoint,
                                   const std::vector<std::string>& algorithms) {
    std::lock_guard<bthread_mutex_t> lock(m_mutex);

    for (const auto& algo : algorithms) {
        if (!IsSafeAlgorithmName(algo)) {
            ERRLOG("Unsafe algorithm name rejected: %s", algo.c_str());
            return false;
        }
    }

    m_workerAlgorithms[endpoint] = algorithms;

    // 写入默认 workers.list（读文件 → 去重 → 追加）
    if (!m_workerListPath.empty()) {
        auto endpoints = ReadWorkerEndpoints();
        if (std::find(endpoints.begin(), endpoints.end(), endpoint) == endpoints.end()) {
            std::ofstream file(m_workerListPath, std::ios::app);
            if (file.is_open()) {
                file << endpoint << "\n";
                INFOLOG("Worker added to list: %s", endpoint.c_str());
            }
        }
    }

    // 写入按算法分列表文件
    for (const auto& algo : algorithms) {
        std::string listPath = GetAlgorithmListPath(algo);
        if (listPath.empty()) continue;

        // 确保目录存在
        std::filesystem::create_directories(
            std::filesystem::path(listPath).parent_path());

        // 读取已有条目
        std::vector<std::string> algoEndpoints;
        {
            std::ifstream ifs(listPath);
            std::string line;
            while (std::getline(ifs, line)) {
                if (!line.empty() && line[0] != '#') algoEndpoints.push_back(line);
            }
        }

        // 去重后追加
        if (std::find(algoEndpoints.begin(), algoEndpoints.end(), endpoint) == algoEndpoints.end()) {
            std::ofstream ofs(listPath, std::ios::app);
            if (ofs.is_open()) {
                ofs << endpoint << "\n";
                INFOLOG("Worker added to algorithm list: algo=%s, endpoint=%s",
                        algo.c_str(), endpoint.c_str());
            }
        }
    }

    INFOLOG("Worker registered: endpoint=%s, algorithms=%d", endpoint.c_str(),
            static_cast<int>(algorithms.size()));
    return true;
}

bool WorkerRegistry::Unregister(const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_mutex);

    // 从 workers.list 移除
    if (!m_workerListPath.empty()) {
        auto endpoints = ReadWorkerEndpoints();
        auto it = std::find(endpoints.begin(), endpoints.end(), endpoint);
        if (it == endpoints.end()) {
            WARNLOG("Worker not found for removal: %s", endpoint.c_str());
            return false;
        }
        endpoints.erase(it);
        RewriteWorkerFile(endpoints);
    }

    // 从各算法分列表文件移除
    auto algoIt = m_workerAlgorithms.find(endpoint);
    if (algoIt != m_workerAlgorithms.end()) {
        for (const auto& algo : algoIt->second) {
            std::string listPath = GetAlgorithmListPath(algo);
            if (!std::filesystem::exists(listPath)) continue;

            std::vector<std::string> algoEndpoints;
            {
                std::ifstream ifs(listPath);
                std::string line;
                while (std::getline(ifs, line)) {
                    if (!line.empty() && line[0] != '#' && line != endpoint)
                        algoEndpoints.push_back(line);
                }
            }

            std::ofstream ofs(listPath, std::ios::trunc);
            if (ofs.is_open()) {
                for (const auto& ep : algoEndpoints) ofs << ep << "\n";
            }
            INFOLOG("Worker removed from algorithm list: algo=%s, endpoint=%s",
                    algo.c_str(), endpoint.c_str());
        }
    }

    m_workerAlgorithms.erase(endpoint);

    INFOLOG("Worker unregistered: endpoint=%s", endpoint.c_str());
    return true;
}

bool WorkerRegistry::HasAlgorithm(const std::string& algorithm) const {
    std::lock_guard<bthread_mutex_t> lock(m_mutex);
    for (const auto& pair : m_workerAlgorithms) {
        for (const auto& algo : pair.second) {
            if (algo == algorithm) return true;
        }
    }
    return false;
}

std::vector<std::pair<std::string, int>> WorkerRegistry::ListAlgorithms() const {
    std::lock_guard<bthread_mutex_t> lock(m_mutex);
    std::unordered_map<std::string, int> algoCounts;
    for (const auto& pair : m_workerAlgorithms) {
        for (const auto& algo : pair.second) {
            algoCounts[algo]++;
        }
    }
    std::vector<std::pair<std::string, int>> result;
    result.reserve(algoCounts.size());
    for (const auto& pair : algoCounts) {
        result.emplace_back(pair.first, pair.second);
    }
    return result;
}

size_t WorkerRegistry::GetWorkerCount() const {
    std::lock_guard<bthread_mutex_t> lock(m_mutex);
    return m_workerAlgorithms.size();
}

std::string WorkerRegistry::GetNamingServiceUrl(const std::string& algorithm) const {
    if (algorithm.empty()) {
        return "file://" + m_workerListPath;
    }
    if (!IsSafeAlgorithmName(algorithm)) return "";
    return "file://" + GetAlgorithmListPath(algorithm);
}

std::string WorkerRegistry::GetAlgorithmListPath(const std::string& algorithm) const {
    if (!IsSafeAlgorithmName(algorithm)) {
        ERRLOG("Unsafe algorithm name rejected: %s", algorithm.c_str());
        return "";
    }
    std::filesystem::path dir = std::filesystem::path(m_workerListPath).parent_path();
    return (dir / ("workers." + algorithm + ".list")).string();
}

std::vector<std::string> WorkerRegistry::ReadWorkerEndpoints() const {
    std::vector<std::string> endpoints;
    std::ifstream file(m_workerListPath);
    if (!file.is_open()) return endpoints;

    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        endpoints.push_back(line);
    }
    return endpoints;
}

void WorkerRegistry::RewriteWorkerFile(const std::vector<std::string>& endpoints) {
    std::string tempPath = m_workerListPath + ".tmp";
    std::ofstream file(tempPath, std::ios::trunc);
    if (!file.is_open()) {
        ERRLOG("Failed to open worker list temp file: %s", tempPath.c_str());
        return;
    }
    file << "# Worker list for brpc file:// naming service\n";
    file << "# Auto-generated by dcp\n";
    file << "# Format: ip:port (one per line)\n\n";
    for (const auto& endpoint : endpoints) {
        file << endpoint << "\n";
    }
    file.close();

    if (std::rename(tempPath.c_str(), m_workerListPath.c_str()) != 0) {
        ERRLOG("Failed to rename worker list file: %s -> %s",
               tempPath.c_str(), m_workerListPath.c_str());
    }
}

}  // namespace dcp
