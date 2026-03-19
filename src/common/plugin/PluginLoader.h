/**
 * @file PluginLoader.h
 * @brief 算法插件动态加载器
 *
 * 扫描指定目录下的 .so 文件，通过 dlopen/dlsym 加载并校验 C ABI 接口，
 * 按算法名称注册到内部 map，供 Worker（compute）和 Master（merge）调用。
 *
 * @see DcpPluginApi.h
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_LOADER_H
#define DCP_COMMON_PLUGIN_PLUGIN_LOADER_H

#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

class PluginLoader {
public:
    PluginLoader() = default;
    ~PluginLoader();

    PluginLoader(const PluginLoader&) = delete;
    PluginLoader& operator=(const PluginLoader&) = delete;

    /**
     * @brief 扫描目录加载所有 .so 插件
     * @param pluginDir 插件目录路径
     * @return true 至少加载了一个插件，false 目录为空或全部失败
     */
    bool LoadFromDirectory(const std::string& pluginDir);

    bool HasPlugin(const std::string& name) const;

    /**
     * @brief 调用插件的 compute 函数
     * @return 0 成功，非 0 失败；插件不存在返回 -1
     */
    int Compute(const std::string& name,
                const std::string& inputJson,
                std::string& outputJson) const;

    /**
     * @brief 调用插件的 merge 函数（可选）
     * @return true 合并成功，false 插件未实现 merge 或合并失败
     */
    bool Merge(const std::string& name,
               const std::vector<std::string>& shardResults,
               std::string& mergedJson) const;

    std::vector<std::string> ListAlgorithms() const;

    /**
     * @brief 获取插件声明的聚合策略（可选接口）
     * @param name 算法名称
     * @return "CONCAT" / "JSON_ARRAY" / "JSON_MERGE" / "NONE"，插件未实现时返回 "JSON_ARRAY"
     */
    std::string GetMergePolicy(const std::string& name) const;

    /**
     * @brief 获取插件声明的结果文件扩展名（可选接口）
     * @param name 算法名称
     * @return 文件扩展名，如 "_tlt.txt"，插件未实现时返回 ".json"
     */
    std::string GetResultExtension(const std::string& name) const;

private:
    struct PluginHandle {
        void* handle = nullptr;
        std::string name;
        int  (*computeFn)(const char*, int, char**, int*) = nullptr;
        void (*freeFn)(char*) = nullptr;
        int  (*mergeFn)(const char**, int, char**, int*) = nullptr;
        const char* (*mergePolicyFn)() = nullptr;       ///< 可选：返回聚合策略字符串
        const char* (*resultExtensionFn)() = nullptr;   ///< 可选：返回结果文件扩展名
    };

    std::unordered_map<std::string, PluginHandle> m_plugins;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_LOADER_H
