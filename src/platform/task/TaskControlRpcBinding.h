/** @brief 执行节点到控制节点的内部任务通信绑定。 */
#ifndef DCP_PLATFORM_TASK_TASK_CONTROL_RPC_BINDING_H
#define DCP_PLATFORM_TASK_TASK_CONTROL_RPC_BINDING_H

#include "transport/TaskRpcBinding.h"

namespace dcp {
/** @brief 使用内部 TaskControlService 和 scope 中的准确控制实例身份。 */
TaskRpcBinding BindTaskControlRpc();
}  // namespace dcp
#endif  // DCP_PLATFORM_TASK_TASK_CONTROL_RPC_BINDING_H
