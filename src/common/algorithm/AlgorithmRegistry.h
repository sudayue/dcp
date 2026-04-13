/**
 * @file AlgorithmRegistry.h
 * @brief 算法注册表，用于单机模式下静态注册算法
 *
 * 提供编译时算法注册机制，避免 dlopen 的复杂性。
 * 算法实现通过静态初始化自动注册到全局注册表。
 */

#ifndef DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H
#define DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H

#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

/**
 * @brief 算法执行函数签名
 *
 * @param payloadJson 输入参数 JSON 字符串
 * @param outputDir 输出目录
 * @param outputPath [out] 输出文件路径
 * @param outputFilename [out] 输出文件名
 * @return 0 成功，非零失败
 */
using AlgorithmExecuteFunc = std::function<int(
    const std::string& payloadJson,
    const std::string& outputDir,
    std::string* outputPath,
    std::string* outputFilename
)>;

/**
 * @brief 算法元信息
 */
struct AlgorithmInfo {
    std::string name;           ///< 算法名称，如 "bellhop-tl"
    std::string version;        ///< 算法版本
    AlgorithmExecuteFunc execute; ///< 执行函数
};

/**
 * @brief 算法注册表（单例）
 *
 * 管理所有已注册算法的元信息和执行函数。
 * 单机模式下，PluginRuntimeInProcess 通过此注册表查找算法。
 *
 * @section usage 使用方式
 *
 * @code
 * // 方式1：静态注册（推荐）
 * static AlgorithmRegistrar registrar("bellhop-tl", info);
 *
 * // 方式2：手动注册
 * AlgorithmRegistry::Instance().Register("bellhop-tl", info);
 *
 * // 查询算法
 * auto* info = AlgorithmRegistry::Instance().GetAlgorithm("bellhop-tl");
 * @endcode
 */
class AlgorithmRegistry {
public:
    /**
     * @brief 获取单例实例
     */
    static AlgorithmRegistry& Instance();

    /**
     * @brief 注册算法
     *
     * @param name 算法名称
     * @param info 算法信息
     */
    void Register(const std::string& name, const AlgorithmInfo& info);

    /**
     * @brief 检查算法是否存在
     */
    bool HasAlgorithm(const std::string& name) const;

    /**
     * @brief 获取算法信息
     *
     * @return 算法信息指针，不存在返回 nullptr
     */
    const AlgorithmInfo* GetAlgorithm(const std::string& name) const;

    /**
     * @brief 列出所有已注册算法
     */
    std::vector<std::string> ListAlgorithms() const;

    /**
     * @brief 清空所有注册（仅用于测试）
     */
    void Clear();

private:
    AlgorithmRegistry() = default;
    ~AlgorithmRegistry() = default;
    AlgorithmRegistry(const AlgorithmRegistry&) = delete;
    AlgorithmRegistry& operator=(const AlgorithmRegistry&) = delete;

    std::unordered_map<std::string, AlgorithmInfo> m_algorithms;
    mutable std::mutex m_mutex;
};

/**
 * @brief 算法注册辅助类
 *
 * 在静态初始化阶段自动注册算法。
 * 通常不直接使用，而是通过 DCP_REGISTER_ALGORITHM 宏。
 */
class AlgorithmRegistrar {
public:
    explicit AlgorithmRegistrar(const std::string& name, const AlgorithmInfo& info) {
        AlgorithmRegistry::Instance().Register(name, info);
    }
};

/**
 * @brief 算法注册宏
 *
 * @param name 算法名称（必须为合法标识符）
 * @param info AlgorithmInfo 对象
 *
 * @code
 * static const dcp::AlgorithmInfo kBellhopInfo = {...};
 * DCP_REGISTER_ALGORITHM(bellhop_tl, kBellhopInfo);
 * @endcode
 */
#define DCP_REGISTER_ALGORITHM(name, info) \
    static ::dcp::AlgorithmRegistrar _dcp_algorithm_registrar_##name(#name, info)

}  // namespace dcp

#endif  // DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H
