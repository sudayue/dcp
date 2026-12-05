#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <dcp/plugin/Process.h>

#include "PluginProcessOptions.h"

namespace dcp {
class YamlReader;
}
namespace dcp::plugin {
PluginLaunchOptions ReadPluginLaunchOptions(
    const YamlReader& reader, std::string_view component, PluginInstanceFields fields = PluginInstanceFields::kRequired
);
int RunConfiguredPluginProcess(
    PluginProcessOptions options, const std::function<PluginCreator(PluginProcessOptions&)>& configure,
    const PluginCommand* command
);
}  // namespace dcp::plugin

#endif
