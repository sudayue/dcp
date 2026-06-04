/**
 * @file PluginRuntime.h
 * @brief Worker 与插件运行时交互的抽象接口
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

#include <string>
#include <unordered_map>
#include <vector>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 从算法索引 map 重建算法名列表（供 PluginRuntime 子类缓存用）
 */
template <typename ValueType>
inline std::vector<std::string> BuildAlgorithmList(
    const std::unordered_map<std::string, ValueType>& index) {
    std::vector<std::string> list;
    list.reserve(index.size());
    for (const auto& [name, value] : index) {
        list.push_back(name);
    }
    return list;
}

/**
 * @brief 已加载插件的基本信息
 */
struct PluginInfo {
    std::string pluginId;                ///< 插件唯一标识
    std::string pluginVersion;           ///< 插件版本号
    std::string displayName;             ///< 显示名称
    std::vector<std::string> algorithms; ///< 算法名列表
};

/**
 * 插件运行时抽象：典型生命周期为
 * LoadFromDirectory →（HasAlgorithm / ListAlgorithms / Execute）→ StopAll。
 * 具体实现由 PluginRuntimeManager 完成（子进程 + brpc）。
 *
 * 运行时插件管理（v2）：
 *   LoadPlugin / UnloadPlugin 支持动态加载/卸载单个插件，无需重启进程。
 */
class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    /**
     * @brief 扫描 pluginRootDir，拉起各插件进程并完成 Handshake
     */
    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    /**
     * @brief 停止所有插件子进程并释放资源
     */
    virtual void StopAll() = 0;

    /// 检查指定算法是否已被加载
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    /// 列出所有已加载的算法名
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    /**
     * 对指定算法执行一次计算；request/response 不可为 nullptr。
     * 成功返回 true 时仍应检查 response 中的 code 是否为业务成功。
     *
     * @param request 算法执行请求
     * @param response 算法执行响应
     * @return true RPC 传输完成（需检查 response），false 传输层失败
     */
    virtual bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                         dcp::plugin::v1::PluginExecuteResponse* response) = 0;

    // ========== 运行时插件管理（单插件加载/卸载）==========

    /**
     * @brief 加载单个插件目录（需包含 plugin.yaml）
     *
     * @param pluginDir 插件包根目录绝对路径
     * @param[out] info  成功时写入插件基本信息（可选）
     * @return true 加载成功
     */
    virtual bool LoadPlugin(const std::string& pluginDir, PluginInfo* info = nullptr) = 0;

    /**
     * @brief 卸载指定 plugin_id 的插件并释放资源
     *
     * @return true 找到并卸载，false plugin_id 未找到
     */
    virtual bool UnloadPlugin(const std::string& pluginId) = 0;

    /**
     * @brief 列出所有已加载的插件信息
     */
    virtual std::vector<PluginInfo> ListLoadedPlugins() const = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H
