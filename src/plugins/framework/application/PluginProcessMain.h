#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <functional>
#include <memory>

#include <dcp/plugin/Process.h>

#include "PluginProcessOptions.h"

namespace dcp {
class YamlReader;
}
namespace dcp::plugin {
class AbiPlugin;
using HostPluginCreator = std::function<std::shared_ptr<AbiPlugin>(std::string&)>;
PluginLaunchOptions ReadPluginLaunchOptions(
    const YamlReader& reader, std::string_view component, PluginInstanceFields fields = PluginInstanceFields::kRequired
);
int RunConfiguredPluginProcess(
    PluginProcessOptions options, const std::function<HostPluginCreator(PluginProcessOptions&)>& configure,
    const PluginCommand* command
);
}  // namespace dcp::plugin

#endif
