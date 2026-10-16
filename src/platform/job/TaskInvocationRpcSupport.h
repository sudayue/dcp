#ifndef DCP_PLATFORM_JOB_TASK_INVOCATION_RPC_SUPPORT_H
#define DCP_PLATFORM_JOB_TASK_INVOCATION_RPC_SUPPORT_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include <google/protobuf/service.h>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "task_execution.pb.h"

namespace dcp::task_rpc {

/** @brief 绑定本进程身份、输入限额和执行授权的 v10 同步协议边界。 */
class TaskInvocationRpcSupport final
{
public:
    /** @brief 同步复核执行元数据及实际输入字节数；返回 std::nullopt 表示授权通过。
     * 成功时可缩短 metadata.remainingTimeout，响应保留该期限；失败时返回拒绝原因。
     */
    using ExecutionAuthorizer = std::function<
        std::optional<execution_contract::ExecutionOutcome>(execution_contract::ExecutionAuthorization& metadata)>;

    /** @brief 构造时固定配置并拥有端口；端口借用的业务服务须覆盖本对象的使用期。
     * @param instanceId 接收请求的本进程实例身份。
     * @param maxInputSize 单次调用允许的最大输入字节数。
     * @param authorize 执行授权端口，必须覆盖本对象使用期。
     * @throws std::invalid_argument 身份、输入上限或执行授权端口无效。
     */
    TaskInvocationRpcSupport(std::string instanceId, std::size_t maxInputSize, ExecutionAuthorizer authorize);

    /** @brief 同步复核执行授权元数据，回复授权结果及业务端口缩短的期限；返回前运行 done。
     * request/response/controller 仅在本方法及 done 中借用；协议或业务异常通过 controller 报告。
     */
    void ConfirmTaskBinding(
        google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) const;
    void ClaimExecution(
        google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) const;

private:
    enum class Purpose
    {
        kBindingConfirmation,
        kExecutionPermit
    };
    void Confirm(
        google::protobuf::RpcController*, const task::v10::BoundTaskHeader*, task::v10::BoundTaskResponse*,
        google::protobuf::Closure*, Purpose
    ) const;
    std::string m_instanceId;
    std::size_t m_maxInputSize;
    ExecutionAuthorizer m_authorize;
};

}  // namespace dcp::task_rpc

#endif
