/**
 * @file AlgorithmRegistry.cpp
 * @brief 算法元数据注册表实现
 */

#include "registry/AlgorithmRegistry.h"

namespace dcp {

void AlgorithmRegistry::Register(const AlgorithmMeta& meta) {
    m_registry[meta.name] = meta;
}

AlgorithmMeta AlgorithmRegistry::Get(const std::string& name) const {
    auto it = m_registry.find(name);
    if (it != m_registry.end()) {
        return it->second;
    }
    AlgorithmMeta defaultMeta;
    defaultMeta.name = name;
    return defaultMeta;
}

bool AlgorithmRegistry::Has(const std::string& name) const {
    return m_registry.count(name) > 0;
}

}  // namespace dcp
