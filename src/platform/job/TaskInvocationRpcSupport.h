#ifndef DCP_PLATFORM_JOB_TASK_INVOCATION_RPC_SUPPORT_H
#define DCP_PLATFORM_JOB_TASK_INVOCATION_RPC_SUPPORT_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include "contracts/ExecutionContract.h"
#include "task_v9.pb.h"

namespace dcp::task_rpc {

/** @brief 绑定本进程身份、输入限额和执行授权的 v9 同步协议边界。 */
class TaskInvocationRpcSupport final
{
public:
    /** @brief 同步复核执行元数据及实际输入字节数；返回 std::nullopt 表示授权通过。
     * 成功时可缩短 metadata.remainingTimeoutMs，响应保留该期限；失败时返回拒绝原因。
     */
    using ExecutionAuthorizer = std::function<
        std::optional<execution_contract::ExecutionOutcome>(execution_contract::ExecutionAuthorization& metadata)>;

    /** @brief 构造时固定配置并拥有端口；端口借用的业务服务须覆盖本对象的使用期。
     * @param instanceId 接收请求的本进程实例身份。
     * @param maxInputBytes 单次调用允许的最大输入字节数。
     * @param authorize 执行授权端口，必须覆盖本对象使用期。
     * @throws std::invalid_argument 身份、输入上限或执行授权端口无效。
     */
    TaskInvocationRpcSupport(std::string instanceId, std::size_t maxInputBytes, ExecutionAuthorizer authorize);

    /** @brief 同步复核执行授权元数据，回复授权结果及业务端口缩短的期限；返回前运行 done。
     * request/response/controller 仅在本方法及 done 中借用；协议或业务异常通过 controller 报告。
     */
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v9::AuthorizeExecutionRequest* request,
        task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) const;

private:
    std::string m_instanceId;
    std::size_t m_maxInputBytes;
    ExecutionAuthorizer m_authorize;
};

}  // namespace dcp::task_rpc

#endif
