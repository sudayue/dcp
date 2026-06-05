/**
 * @file PluginRuntimeDylib.h
 * @brief 基于 dlopen 的进程内插件运行时
 *
 * 实现 PluginRuntime 接口，通过 dlopen/dlsym 加载插件 .so 文件，
 * 直接调用 IPlugin 接口方法，无进程隔离和 RPC 开销。
 *
 * 适用场景：单机模式（Standalone）、开发测试、对延迟敏感的场景。
 *
 * @see PluginRuntime
 * @see IPlugin
 */

#ifndef DCP_COMMON_PLUGIN_RUNTIME_PLUGIN_RUNTIME_DYLIB_H
#define DCP_COMMON_PLUGIN_RUNTIME_PLUGIN_RUNTIME_DYLIB_H

#include <bthread/mutex.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "plugin/IPlugin.h"
#include "plugin/PluginManifest.h"
#include "plugin/PluginRuntime.h"

namespace dcp {

/**
 * @brief dlopen 插件运行时（旧路径，仅 standalone 模式使用）
 *
 * 扫描插件目录中的 plugin.yaml，对含 library 字段的包 dlopen 其 .so 文件，
 * 通过 DCPCreatePlugin/DCPDestroyPlugin 管理 IPlugin 生命周期。
 *
 * @deprecated 当前架构插件始终以独立进程运行（Model A）：
 *   Worker → posix_spawn → dcp_PluginHost → dlopen → 插件 .so
 * 本类仅在 standalone 模式中用于进程内 dlopen 加载，生产环境不使用。
 * 新增 dlopen 调用方请走 PluginHost 路径，不要在此类中扩展。
 */
class PluginRuntimeDylib : public PluginRuntime {
public:
    PluginRuntimeDylib() = default;
    ~PluginRuntimeDylib() override;

    PluginRuntimeDylib(const PluginRuntimeDylib&) = delete;
    PluginRuntimeDylib& operator=(const PluginRuntimeDylib&) = delete;

    /// @copydoc dcp::PluginRuntime::LoadFromDirectory
    bool LoadFromDirectory(const std::string& pluginRootDir) override;
    /// @copydoc dcp::PluginRuntime::StopAll
    void StopAll() override;
    /// @copydoc dcp::PluginRuntime::HasAlgorithm
    bool HasAlgorithm(const std::string& algorithm) const override;
    /// @copydoc dcp::PluginRuntime::ListAlgorithms
    std::vector<std::string> ListAlgorithms() const override;
    /// @copydoc dcp::PluginRuntime::Execute
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    /// @copydoc dcp::PluginRuntime::LoadPlugin
    bool LoadPlugin(const std::string& pluginDir, PluginInfo* info = nullptr) override;
    /// @copydoc dcp::PluginRuntime::UnloadPlugin
    bool UnloadPlugin(const std::string& pluginId) override;
    /// @copydoc dcp::PluginRuntime::ListLoadedPlugins
    std::vector<PluginInfo> ListLoadedPlugins() const override;

private:
    /** 单个已加载的插件实例 */
    struct LoadedPlugin {
        PluginManifest manifest;                                          ///< 插件 manifest
        void* dlHandle = nullptr;                                         ///< dlopen 句柄
        std::unique_ptr<IPlugin, DestroyPluginFunc> plugin{nullptr, nullptr}; ///< 插件实例
    };

    /** dlopen 单个 .so 并构造 IPlugin 实例 */
    bool LoadSinglePlugin(const PluginManifest& manifest, LoadedPlugin* out);

    mutable bthread::Mutex m_mutex;                                       ///< 保护以下容器
    std::vector<std::shared_ptr<LoadedPlugin>> m_plugins;                  ///< 已加载插件列表
    std::unordered_map<std::string, std::shared_ptr<LoadedPlugin>> m_algorithmIndex; ///< 算法→插件映射
    std::vector<std::string> m_cachedAlgorithmList;                        ///< 算法名缓存
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_RUNTIME_PLUGIN_RUNTIME_DYLIB_H
