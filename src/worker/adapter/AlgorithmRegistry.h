/**
 * @file AlgorithmRegistry.h
 * @brief 算法适配器注册表头文件
 *
 * 管理算法适配器的注册与查找，Worker 根据任务类型动态选择适配器执行。
 * 采用非拥有指针语义，适配器生命周期由 WorkerApp 管理。
 *
 * @see dcp::AlgorithmAdapter
 */

#ifndef DCP_WORKER_ADAPTER_ALGORITHM_REGISTRY_H
#define DCP_WORKER_ADAPTER_ALGORITHM_REGISTRY_H

#include <string>
#include <unordered_map>
#include <vector>

#include "adapter/AlgorithmAdapter.h"

namespace dcp {

/**
 * @class AlgorithmRegistry
 * @brief 算法适配器注册表
 *
 * 按算法名称存储适配器指针，支持 O(1) 查找。
 */
class AlgorithmRegistry {
public:
    /**
     * @brief 注册算法适配器
     * @param name 算法名称，如 "bellhop-tl"
     * @param adapter 适配器指针，非拥有
     */
    void Register(const std::string& name, AlgorithmAdapter* adapter);

    /**
     * @brief 按名称获取适配器
     * @param name 算法名称
     * @return 适配器指针，未找到返回 nullptr
     */
    AlgorithmAdapter* Get(const std::string& name) const;

    /**
     * @brief 检查是否已注册指定算法
     * @param name 算法名称
     * @return true 已注册，false 未注册
     */
    bool Has(const std::string& name) const;

    /**
     * @brief 返回所有已注册的算法名称列表
     * @return 算法名称向量
     */
    std::vector<std::string> ListAlgorithms() const;

private:
    std::unordered_map<std::string, AlgorithmAdapter*> m_adapters;
};

}  // namespace dcp

#endif  // DCP_WORKER_ADAPTER_ALGORITHM_REGISTRY_H
