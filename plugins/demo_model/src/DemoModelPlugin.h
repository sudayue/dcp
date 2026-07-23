/**
 * @file DemoModelPlugin.h
 * @brief DemoModel 源码构建插件的 IPlugin 实现
 *
 * 算法（SolveDemoModel）直接链接进 .so，无需 dlopen。属源码构建插件范式
 * （与 bellhop 同类），不使用 model_info.json（ZIP 算法包归 dcp_model_manager）。
 */

#ifndef DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H
#define DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H

#include "plugins/IPlugin.h"
#include "plugins/PluginConstants.h"

namespace dcp {

class DemoModelPlugin : public IPlugin {
public:
    explicit DemoModelPlugin(const PluginManifest& manifest) : m_manifest(manifest) {}
    ~DemoModelPlugin() override = default;

    std::string GetRouteKey() const override { return "demo_model"; }
    const PluginManifest& GetManifest() const override { return m_manifest; }
    int Initialize() override { return kPluginErrorOk; }
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;
    bool IsHealthy() const override { return true; }

private:
    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H
