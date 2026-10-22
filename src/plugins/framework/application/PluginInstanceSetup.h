#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_INSTANCE_SETUP_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_INSTANCE_SETUP_H

#include <string>

#include "PluginProcessOptions.h"
#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/execution/PluginInstanceConfiguration.h"

namespace dcp::plugin {
/** @brief 派生实际能力、校验发布关系并装配或复核进程预算；不创建文件、线程或通信。
 * @throws std::invalid_argument 内存包络、容量覆盖、操作能力、派生名称或 Workflow 连接关系无效。
 */
PluginInstanceConfiguration PreparePluginInstance(
    const Plugin& plugin, const PluginProcessOptions& options, std::string instanceId
);
}  // namespace dcp::plugin
#endif
