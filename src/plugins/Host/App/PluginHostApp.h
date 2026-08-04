/**
 * @file PluginHostApp.h
 * @brief PluginHost 正式服务生命周期
 */

#ifndef DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
#define DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H

#include <memory>

#include "plugins/Core/PluginProcessConfig.h"

namespace dcp {

struct PluginHostAppOptions
{
    PluginProcessConfig process;
    int startupNotifyFd = -1;
};

class PluginHostApp
{
public:
    explicit PluginHostApp(PluginHostAppOptions options);
    ~PluginHostApp();

    PluginHostApp(const PluginHostApp&) = delete;
    PluginHostApp& operator=(const PluginHostApp&) = delete;

    bool Start();
    void RunUntilAskedToQuit();
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
