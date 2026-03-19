/**
 * @file AlgorithmRegistry.h
 * @brief 算法元数据注册表
 *
 * Master 端维护的轻量级注册表，存储 Worker 注册时上报的算法元数据。
 * JobRuntime::AggregateResults 通过此注册表查询聚合策略和结果文件扩展名，
 * 从而完全消除对 PluginLoader 的依赖。
 *
 * 生命周期：由 MasterApp 持有，通过 SetAlgorithmRegistry 注入 JobRuntime。
 * Worker 注册时由 MasterServiceImpl::RegisterWorker 填充。
 */

#ifndef DCP_MASTER_REGISTRY_ALGORITHM_REGISTRY_H
#define DCP_MASTER_REGISTRY_ALGORITHM_REGISTRY_H

#include <string>
#include <unordered_map>

#include "policy/MergePolicy.h"

namespace dcp {

/**
 * @struct AlgorithmMeta
 * @brief 算法元数据
 *
 * Worker 注册时通过 RegisterWorkerRequest.algorithm_meta 上报，
 * 也可通过插件的可选 C ABI 接口（dcp_plugin_merge_policy / dcp_plugin_result_extension）读取。
 */
struct AlgorithmMeta {
    std::string name;
    MergePolicy mergePolicy = MergePolicy::JSON_ARRAY;  ///< 聚合策略，默认 JSON_ARRAY
    std::string resultExtension = ".json";              ///< 结果文件扩展名，默认 .json
};

/**
 * @class AlgorithmRegistry
 * @brief 算法元数据注册表
 *
 * 线程安全性：当前实现不加锁，Worker 注册在 Master 启动后陆续发生，
 * 聚合操作在任务完成后触发，二者存在时间先后关系，实际使用中不会并发冲突。
 * 如需严格线程安全，可为 m_registry 加 mutex。
 */
class AlgorithmRegistry {
public:
    AlgorithmRegistry() = default;

    /**
     * @brief 注册算法元数据
     *
     * 同名算法重复注册时，新数据覆盖旧数据（Worker 重启场景）。
     *
     * @param meta 算法元数据
     */
    void Register(const AlgorithmMeta& meta);

    /**
     * @brief 查询算法元数据
     *
     * @param name 算法名称
     * @return 元数据，不存在时返回带默认值的 AlgorithmMeta
     */
    AlgorithmMeta Get(const std::string& name) const;

    /**
     * @brief 是否已注册指定算法
     */
    bool Has(const std::string& name) const;

private:
    std::unordered_map<std::string, AlgorithmMeta> m_registry;
};

}  // namespace dcp

#endif  // DCP_MASTER_REGISTRY_ALGORITHM_REGISTRY_H
