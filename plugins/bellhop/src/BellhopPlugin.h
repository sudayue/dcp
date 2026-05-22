/**
 * @file BellhopPlugin.h
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 将 Bellhop 声学计算算法封装为标准 IPlugin 接口，供框架通过
 * PluginRuntimeDylib（dlopen）或 PluginHost（独立进程）加载。
 */

#ifndef DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H
#define DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H

#include "plugin/IPlugin.h"
#include "plugin/PluginManifest.h"

namespace dcp {

class BellhopPlugin : public IPlugin {
public:
    explicit BellhopPlugin(const PluginManifest& manifest);

    const PluginManifest& GetManifest() const override;
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;
    bool IsHealthy() const override;

private:
    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H
