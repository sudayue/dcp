/**
 * @file DemoModelPlugin.h
 * @brief DemoModel 源码构建插件的 IPlugin 实现
 *
 * 算法（SolveDemoModel）直接链接进 .so，无需 dlopen。属源码构建插件范式
 * （与 bellhop 同类），不使用 model_info.json / GenericDylibPlugin。
 */

#ifndef DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H
#define DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H

#include "plugin/IPlugin.h"
#include "plugin/PluginManifest.h"
#include "plugin/PluginConstants.h"

namespace dcp {

class DemoModelPlugin : public IPlugin {
public:
    explicit DemoModelPlugin(const PluginManifest& manifest) : m_manifest(manifest) {}
    ~DemoModelPlugin() override = default;

    const PluginManifest& GetManifest() const override { return m_manifest; }
    int Initialize() override { return kPluginErrorOk; }
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;
    bool IsHealthy() const override { return true; }

private:
    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_DEMO_MODEL_DEMO_MODEL_PLUGIN_H
