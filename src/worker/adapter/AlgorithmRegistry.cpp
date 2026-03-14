/**
 * @file AlgorithmRegistry.cpp
 * @brief 算法适配器注册表实现文件
 *
 * @see dcp::AlgorithmRegistry
 */

#include "adapter/AlgorithmRegistry.h"

namespace dcp {

void AlgorithmRegistry::Register(const std::string& name, AlgorithmAdapter* adapter) {
    if (name.empty() || adapter == nullptr) {
        return;
    }
    m_adapters[name] = adapter;
}

AlgorithmAdapter* AlgorithmRegistry::Get(const std::string& name) const {
    auto it = m_adapters.find(name);
    if (it == m_adapters.end()) {
        return nullptr;
    }
    return it->second;
}

bool AlgorithmRegistry::Has(const std::string& name) const {
    return m_adapters.find(name) != m_adapters.end();
}

std::vector<std::string> AlgorithmRegistry::ListAlgorithms() const {
    std::vector<std::string> result;
    result.reserve(m_adapters.size());
    for (const auto& pair : m_adapters) {
        result.push_back(pair.first);
    }
    return result;
}

}  // namespace dcp
