/** @brief 四种任务 RPC 的角色绑定；只供通信适配层使用。 */
#ifndef DCP_TRANSPORT_TASK_RPC_BINDING_H
#define DCP_TRANSPORT_TASK_RPC_BINDING_H

#include <functional>
#include <string>

#include "contracts/TaskScope.h"

namespace google::protobuf {
class MethodDescriptor;
}

namespace dcp {
/** @brief 方法必须来自进程生命周期稳定的生成协议；实例规则交付拥有字符串。
 * 客户端构造时验证四个方法的名称、所属服务和请求/响应合同，不接管 descriptor。
 * expectedInstance 不得借用寿命短于客户端的对象；节点/控制角色由所属装配层绑定。
 */
struct TaskRpcBinding
{
    const google::protobuf::MethodDescriptor* invokeChild = nullptr;
    const google::protobuf::MethodDescriptor* authorizeExecution = nullptr;
    const google::protobuf::MethodDescriptor* reportExecutionState = nullptr;
    const google::protobuf::MethodDescriptor* cancelChild = nullptr;
    std::function<std::string(const execution_contract::TaskScope&)> expectedInstance;
};
}  // namespace dcp
#endif  // DCP_TRANSPORT_TASK_RPC_BINDING_H
