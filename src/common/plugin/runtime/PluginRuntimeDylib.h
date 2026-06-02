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
 * @brief dlopen 插件运行时
 *
 * 扫描插件目录中的 plugin.yaml，对含 library 字段的包 dlopen 其 .so 文件，
 * 通过 DCPCreatePlugin/DCPDestroyPlugin 管理 IPlugin 生命周期。
 */
class PluginRuntimeDylib : public PluginRuntime {
public:
    PluginRuntimeDylib() = default;
    ~PluginRuntimeDylib() override;

    PluginRuntimeDylib(const PluginRuntimeDylib&) = delete;
    PluginRuntimeDylib& operator=(const PluginRuntimeDylib&) = delete;

    bool LoadFromDirectory(const std::string& pluginRootDir) override;
    void StopAll() override;
    bool HasAlgorithm(const std::string& algorithm) const override;
    std::vector<std::string> ListAlgorithms() const override;
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    // 运行时插件管理
    bool LoadPlugin(const std::string& pluginDir, PluginInfo* info = nullptr) override;
    bool UnloadPlugin(const std::string& pluginId) override;
    std::vector<PluginInfo> ListLoadedPlugins() const override;

private:
    /** 单个已加载的插件实例 */
    struct LoadedPlugin {
        PluginManifest manifest;
        void* dlHandle = nullptr;
        std::unique_ptr<IPlugin, DestroyPluginFunc> plugin{nullptr, nullptr};
    };

    /** dlopen 单个 .so 并构造 IPlugin 实例 */
    bool LoadSinglePlugin(const PluginManifest& manifest, LoadedPlugin* out);

    mutable bthread::Mutex m_mutex;
    std::vector<std::shared_ptr<LoadedPlugin>> m_plugins;
    std::unordered_map<std::string, std::shared_ptr<LoadedPlugin>> m_algorithmIndex;
    std::vector<std::string> m_cachedAlgorithmList;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_RUNTIME_PLUGIN_RUNTIME_DYLIB_H
