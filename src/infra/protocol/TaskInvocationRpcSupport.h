#ifndef DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H
#define DCP_INFRA_PROTOCOL_TASK_INVOCATION_RPC_SUPPORT_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include "contracts/ChildInvocation.h"
#include "task_v4.pb.h"

namespace dcp::task_rpc {

/** @brief 绑定本进程身份、输入限额和业务端口，共用子调用与执行授权的 v4 协议边界。 */
class TaskInvocationRpcSupport final
{
public:
    /** @brief 同步检查父作用域；返回 std::nullopt 表示通过，否则返回拒绝原因。 */
    using CallerValidator =
        std::function<std::optional<execution_contract::ExecutionOutcome>(const execution_contract::TaskScope&)>;
    /** @brief 同步复核执行元数据及实际输入字节数；返回 std::nullopt 表示授权通过。
     * 成功时可缩短 metadata.remainingTimeoutMs，响应保留该期限；失败时返回拒绝原因。
     */
    using ExecutionAuthorizer = std::function<std::optional<execution_contract::ExecutionOutcome>(
        execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
    )>;

    struct Ports
    {
        ExecutionAuthorizer authorizeExecution;
        execution_contract::ChildInvokePort invokeChild;
        /// 本机节点在派发前检查父作用域；控制端留空，由 invokeChild 内的 TaskCoordinator 完成检查。
        CallerValidator validateCaller;
    };

    /** @brief 构造时固定配置并拥有端口；端口借用的业务服务须覆盖本对象的使用期。
     * @param instanceId 接收请求的本进程实例身份。
     * @param maxInputBytes 单次调用允许的最大输入字节数。
     * @param ports 执行授权和子调用端口必填，父作用域校验按角色提供。
     * @throws std::invalid_argument 缺少执行授权或子调用端口。
     */
    TaskInvocationRpcSupport(std::string instanceId, std::size_t maxInputBytes, Ports ports);

    /** @brief 校验并派发子调用；业务完成可以内联或异步，重复完成和发起异常只交付一次响应。
     * request 仅在本方法内借用；controller/response 借用至 done 返回，done 的完成权交给本方法。
     * 异步回复独立保留请求关联和完成权，不借用本适配对象；编码异常通过 controller 报告。
     */
    void InvokeChild(
        google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
        task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
    ) const;

    /** @brief 同步复核执行授权元数据，回复授权结果及业务端口缩短的期限；返回前运行 done。
     * request/response/controller 仅在本方法及 done 中借用；协议或业务异常通过 controller 报告。
     */
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
        task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) const;

private:
    std::string m_instanceId;
    std::size_t m_maxInputBytes;
    Ports m_ports;
};

}  // namespace dcp::task_rpc

#endif
