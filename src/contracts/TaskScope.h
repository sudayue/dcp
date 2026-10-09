/** @file TaskScope.h
 * @brief 一次节点/插件执行绑定的任务作用域值，不拥有同步和传输资源。
 */
#ifndef DCP_CONTRACTS_TASK_SCOPE_H
#define DCP_CONTRACTS_TASK_SCOPE_H

#include <cstddef>
#include <string>

#include "PluginDescriptor.h"

namespace dcp::execution_contract {

/** @brief 由 Platform 颁发并校验的作用域；调用者提供的父标识不能替代有效作用域。
 * root 深度为 0；节点进程、插件进程和 scopeId 绑定一次真实执行，不能跨重启复用。
 */
struct TaskScope
{
    std::string rootTaskId;
    std::string taskId;
    std::string parentTaskId;
    std::string scopeId;
    std::string controlInstanceId;
    std::string nodeInstanceId;
    std::string pluginInstanceId;
    PluginOperationKind kind = PluginOperationKind::kCompute;
    std::size_t depth = 0;
};

/** @brief 比较完整绑定；任何字段变化都不代表同一次执行授权。 */
inline bool operator==(const TaskScope& left, const TaskScope& right) noexcept
{
    return left.rootTaskId == right.rootTaskId && left.taskId == right.taskId &&
           left.parentTaskId == right.parentTaskId && left.scopeId == right.scopeId &&
           left.controlInstanceId == right.controlInstanceId && left.nodeInstanceId == right.nodeInstanceId &&
           left.pluginInstanceId == right.pluginInstanceId && left.kind == right.kind && left.depth == right.depth;
}

inline bool operator!=(const TaskScope& left, const TaskScope& right) noexcept
{
    return !(left == right);
}

}  // namespace dcp::execution_contract
#endif  // DCP_CONTRACTS_TASK_SCOPE_H
