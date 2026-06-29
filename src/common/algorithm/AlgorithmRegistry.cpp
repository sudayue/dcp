/**
 * @file AlgorithmRegistry.cpp
 * @brief 算法注册表实现
 */

#include "algorithm/AlgorithmRegistry.h"
#include <optional>

namespace dcp {

AlgorithmRegistry& AlgorithmRegistry::Instance() {
    static AlgorithmRegistry instance;
    return instance;
}

void AlgorithmRegistry::Register(const std::string& name, const AlgorithmInfo& info) {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_algorithms[name] = info;
}

bool AlgorithmRegistry::HasAlgorithm(const std::string& name) const {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_algorithms.find(name) != m_algorithms.end();
}

std::optional<AlgorithmInfo> AlgorithmRegistry::GetAlgorithm(const std::string& name) const {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto it = m_algorithms.find(name);
    if (it != m_algorithms.end()) {
        return it->second;  // 返回值的拷贝，锁释放后仍然安全
    }
    return std::nullopt;
}

std::vector<std::string> AlgorithmRegistry::ListAlgorithms() const {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::vector<std::string> result;
    result.reserve(m_algorithms.size());
    for (const auto& kv : m_algorithms) {
        result.push_back(kv.first);
    }
    return result;
}

void AlgorithmRegistry::Clear() {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_algorithms.clear();
}

}  // namespace dcp
