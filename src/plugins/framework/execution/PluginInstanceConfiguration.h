#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H

#include <string>

#include "plugins/framework/api/PluginExecutionConfig.h"

namespace dcp::plugin {
/** @brief 本代唯一有效执行配置与进程身份；登记投影不作为运行配置。 */
struct PluginInstanceConfiguration
{
    PluginExecutionConfig execution;
    std::string instanceId;
    std::string instanceName;
};
}  // namespace dcp::plugin
#endif
