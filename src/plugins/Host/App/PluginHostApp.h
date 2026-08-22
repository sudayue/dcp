/**
 * @file PluginHostApp.h
 * @brief PluginHost 正式服务生命周期（IPlugin 源码插件宿主）
 */

#ifndef DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
#define DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H

#include "plugins/Core/PluginHostAppBase.h"
#include "plugins/Core/PluginProcessConfig.h"

namespace dcp {

struct PluginHostAppOptions
{
    PluginProcessConfig process;
    int startupNotifyFd = -1;
};

/** @brief IPlugin 源码插件宿主：加载 plugin.yaml + .so，生命周期骨架见 PluginHostAppBase */
class PluginHostApp : public plugin::PluginHostAppBase
{
public:
    explicit PluginHostApp(PluginHostAppOptions options);
    ~PluginHostApp();

    PluginHostApp(const PluginHostApp&) = delete;
    PluginHostApp& operator=(const PluginHostApp&) = delete;

protected:
    bool LoadExecutorLocked(const PluginProcessConfig& config, LoadedExecutor* loaded) override;
    bool OnServerStartedLocked() override;
    void OnResetExtrasLocked() override;
    const char* HostDisplayName() const override;

private:
    int m_startupNotifyFd = -1;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
