/** @brief 插件到本机执行节点的任务通信绑定。 */
#ifndef DCP_PLUGIN_EXECUTION_PLUGIN_TASK_RPC_BINDING_H
#define DCP_PLUGIN_EXECUTION_PLUGIN_TASK_RPC_BINDING_H

#include "transport/TaskRpcBinding.h"

namespace dcp::plugin {
/** @brief 使用公共 TaskInvocationService 和 scope 中的准确节点实例身份。 */
TaskRpcBinding BindPluginTaskRpc();
}  // namespace dcp::plugin
#endif  // DCP_PLUGIN_EXECUTION_PLUGIN_TASK_RPC_BINDING_H
