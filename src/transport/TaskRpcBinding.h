/** @brief 任务 RPC 的角色绑定；只供通信适配层使用。 */
#ifndef DCP_TRANSPORT_TASK_RPC_BINDING_H
#define DCP_TRANSPORT_TASK_RPC_BINDING_H

namespace google::protobuf {
class MethodDescriptor;
}

namespace dcp {
/** @brief 方法必须来自进程生命周期稳定的生成协议。
 * 客户端构造时验证方法的名称、所属服务和请求/响应合同，不接管 descriptor。
 * 每次调用的接收方实例由所属业务记录提供，发送方实例固定在客户端。
 */
struct TaskRpcBinding
{
    const google::protobuf::MethodDescriptor* confirmTaskBinding = nullptr;
    const google::protobuf::MethodDescriptor* claimExecution = nullptr;
    const google::protobuf::MethodDescriptor* reportExecutionState = nullptr;
    const google::protobuf::MethodDescriptor* cancelChild = nullptr;
    const google::protobuf::MethodDescriptor* invokeChildStream = nullptr;
    /// 公共插件绑定用于确认一次授权；内部控制绑定不提供此查询，不推测角色。
    const google::protobuf::MethodDescriptor* queryTaskDelivery = nullptr;
    const google::protobuf::MethodDescriptor* acquireActivity = nullptr;
    const google::protobuf::MethodDescriptor* queryActivity = nullptr;
    const google::protobuf::MethodDescriptor* releaseActivity = nullptr;
};
}  // namespace dcp
#endif  // DCP_TRANSPORT_TASK_RPC_BINDING_H
