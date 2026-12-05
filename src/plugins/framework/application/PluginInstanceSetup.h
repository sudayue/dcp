#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_INSTANCE_SETUP_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_INSTANCE_SETUP_H

#include <string>

#include <nlohmann/json_fwd.hpp>

#include "PluginProcessOptions.h"
#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/execution/PluginInstanceConfiguration.h"

namespace dcp::plugin {
/** @brief 派生实际能力、校验发布关系并冻结执行配置；不创建文件、线程或通信。
 * @throws std::invalid_argument 容量覆盖、操作能力、派生名称或 Workflow 连接关系无效。
 */
PluginInstanceConfiguration PreparePluginInstance(
    const PluginPublication& plugin, const PluginProcessOptions& options, std::string instanceId
);
/** @brief 从同一冻结配置生成实际运维描述，不创建运行资源。 */
nlohmann::json DescribePluginInstance(
    const PluginPublication& plugin, const PluginProcessOptions& options, const PluginInstanceConfiguration& setup
);
}  // namespace dcp::plugin
#endif
