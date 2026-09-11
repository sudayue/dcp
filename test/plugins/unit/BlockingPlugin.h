/** @brief 宿主退出测试用挂死算法插件 */
#ifndef DCP_TEST_PLUGINS_BLOCKING_PLUGIN_H
#define DCP_TEST_PLUGINS_BLOCKING_PLUGIN_H

#include "plugins/IPlugin.h"

namespace dcp {
class BlockingPlugin final : public IPlugin
{
public:
    explicit BlockingPlugin(const PluginManifest& manifest) : m_manifest(manifest) {}
    std::string GetRouteKey() const override { return "blocking"; }
    const PluginManifest& GetManifest() const override { return m_manifest; }
    int Initialize() override { return 0; }
    bool IsHealthy() const override { return true; }
    int Execute(const ExecutionContext& context, ExecutionResult* result) override;

private:
    PluginManifest m_manifest;
};
}  // namespace dcp
#endif  // DCP_TEST_PLUGINS_BLOCKING_PLUGIN_H
