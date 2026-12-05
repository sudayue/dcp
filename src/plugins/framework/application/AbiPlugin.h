#ifndef DCP_PLUGIN_FRAMEWORK_APPLICATION_ABI_PLUGIN_H
#define DCP_PLUGIN_FRAMEWORK_APPLICATION_ABI_PLUGIN_H

#include <filesystem>
#include <memory>

#include <nlohmann/json_fwd.hpp>

namespace dcp::plugin {
class Plugin;
struct AbiPluginInstance;
struct HostedExecution;

std::unique_ptr<Plugin> CreateAbiPlugin(
    std::shared_ptr<AbiPluginInstance> instance, const nlohmann::json& description, std::filesystem::path snapshot = {}
);
std::shared_ptr<const HostedExecution> MakeAbiExecutionPorts(bool native);
}  // namespace dcp::plugin

#endif
